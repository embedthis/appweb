/*
    fast-reap-event-mark.tst.c - The FastCGI reap event keeps its request alive until it runs.

    When a launched FastCGI app exits, the reap handler queues an event per outstanding request on the request's
    dispatcher. If the request closes before that event runs, the event is the only reference to the request, so
    the event must mark its data for the collector. The event also waits briefly so a response still in the
    socket can be read first.
 */

#include "testme.h"
#define ME_COM_FAST 1
/* Match the generated product build: these switches affect the Http structure layout. */
#define ME_HTTP_HTTP2 1
#define ME_HTTP_WEB_SOCKETS 1
#include "appweb.h"

#if ME_UNIX_LIKE
#include <sys/wait.h>

#define httpFastInit reapTestFastInit
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-conversion"
#endif
#include "../../src/modules/fastHandler.c"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

typedef struct Sentinel {
    int unused;
} Sentinel;

static int sentinelFreed;

static void manageSentinel(Sentinel *sentinel, int flags)
{
    if (flags & MPR_MANAGE_FREE) {
        sentinelFreed = 1;
    }
}

static MprEvent *findEvent(MprDispatcher *dispatcher, cchar *name)
{
    MprEvent *q, *event;

    q = dispatcher->eventQ;
    for (event = q->next; event != q; event = event->next) {
        if (smatch(event->name, name)) {
            return event;
        }
    }
    return NULL;
}

/*
    Return the pid of a child that has exited but is not yet reaped
 */
static pid_t exitedChild(void)
{
    siginfo_t info;
    pid_t     pid;

    if ((pid = fork()) == 0) {
        _exit(0);
    }
    waitid(P_PID, (id_t) pid, &info, WEXITED | WNOWAIT);
    return pid;
}

static void reapEventMarksRequest(void)
{
    MprDispatcher *dispatcher;
    HttpStream    *stream;
    FastApp       *app;
    FastRequest   *req;
    MprEvent      *event;
    Sentinel      *sentinel;

    //  No events thread runs, so the reap event stays queued on this dispatcher
    dispatcher = mprCreateDispatcher("fast-reap-test", 0);
    mprAddRoot(dispatcher);

    stream = mprAllocZeroed(sizeof(HttpStream));
    stream->dispatcher = dispatcher;
    mprAddRoot(stream);

    app = mprAllocObj(FastApp, manageFastApp);
    app->fast = allocFast();
    app->requests = mprCreateList(0, 0);
    app->sockets = mprCreateList(0, 0);
    app->exitStatus = -1;
    mprAddRoot(app);

    //  The sentinel is reachable only through the request, so its release shows the request was collected
    sentinel = mprAllocObj(Sentinel, manageSentinel);
    req = mprAllocObj(FastRequest, manageFastRequest);
    req->fast = app->fast;
    req->app = app;
    req->stream = stream;
    req->heldBody = (MprList*) sentinel;
    mprAddItem(app->requests, req);

    app->pid = exitedChild();
    ttrue(app->pid > 0, "fork an app that exits");
    reapSignalHandler(app, NULL);
    teqi(app->exitStatus, 0, "app is reaped");

    event = findEvent(dispatcher, "fast-reap");
    ttrue(event != NULL, "reap event is queued on the request's dispatcher");
    if (event) {
        ttrue(event->data == req, "reap event carries the request");
        ttrue((event->flags & MPR_EVENT_STATIC_DATA) == 0, "reap event marks the request");
        ttrue(event->period >= 10, "reap event waits for a pending response");
    }

    //  The request closes before the event runs: only the queued event refers to it now
    mprRemoveItem(app->requests, req);
    req = NULL;
    sentinel = NULL;
    mprGC(MPR_GC_FORCE | MPR_GC_COMPLETE);
    mprGC(MPR_GC_FORCE | MPR_GC_COMPLETE);
    tfalse(sentinelFreed, "request survives collection while its reap event is queued");

    //  Once the event is gone the request is collectable
    if (event) {
        mprRemoveEvent(event);
    }
    mprGC(MPR_GC_FORCE | MPR_GC_COMPLETE);
    mprGC(MPR_GC_FORCE | MPR_GC_COMPLETE);
    ttrue(sentinelFreed, "request is collected after its event is removed");

    mprRemoveRoot(app);
    mprRemoveRoot(stream);
    mprRemoveRoot(dispatcher);
}
#endif

int main(int argc, char **argv)
{
#if ME_UNIX_LIKE
    mprCreate(argc, argv, MPR_USER_EVENTS_THREAD);
    mprStart();
    httpCreate(HTTP_SERVER_SIDE | HTTP_CLIENT_SIDE);
    reapTestFastInit(HTTP, 0);
    reapEventMarksRequest();
    mprDestroy();
#else
    tskip("FastCGI is ME_UNIX_LIKE only");
#endif
    return 0;
}
