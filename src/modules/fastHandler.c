/*
    fastHandler.c -- FastCGI handler

    This handler supports the FastCGI spec: https://github.com/fast-cgi/spec/blob/master/spec.md

    It supports launching FastCGI applications and connecting to pre-existing FastCGI applications.
    It will multiplex multiple simultaneous requests to one or more FastCGI apps.

    <Route /fast>
        LoadModule fastHandler libmod_fast
        AddHandler fastHandler php
        FastConnect 127.0.0.1:9991 launch="/usr/local/bin/php-cgi" min=1 max=2 count=500 timeout=5mins multiplex=1
    </Route>

    The interpreter can also come from "Action application/x-php /usr/local/bin/php-cgi" when there is no launch=.
    Prefer launch=: an Action is server-wide. An interpreter is started with no arguments and each script reaches it
    as SCRIPT_FILENAME.

    Copyright (c) All Rights Reserved. See copyright notice at the bottom of the file.
 */

/*********************************** Includes *********************************/

#include    "appweb.h"

#if ME_COM_FAST && ME_UNIX_LIKE
/************************************ Locals ***********************************/

#define FAST_VERSION           1
#define FAST_DEBUG             0            //  For debugging (keeps filedes open in FastCGI for debug output)

/*
    FastCGI spec packet types
 */
#define FAST_REAP              0            //  Proxy has been reaped (not part of spec)
#define FAST_BEGIN_REQUEST     1            //  Start new request - sent to FastCGI
#define FAST_ABORT_REQUEST     2            //  Abort request - sent to FastCGI
#define FAST_END_REQUEST       3            //  End request - received from FastCGI
#define FAST_PARAMS            4            //  Send params to FastCGI
#define FAST_STDIN             5            //  Post body data
#define FAST_STDOUT            6            //  Response body
#define FAST_STDERR            7            //  FastCGI app errors
#define FAST_DATA              8            //  Additional data to application (unused)
#define FAST_GET_VALUES        9            //  Query FastCGI app (unused)
#define FAST_GET_VALUES_RESULT 10           //  Query result
#define FAST_UNKNOWN_TYPE      11           //  Unknown management request
#define FAST_MAX               11           //  Max type

/*
    Pseudo types
 */
 #define FAST_COMMS_ERROR      12           //  Communications error
 #define FAST_APP_CLOSED       13           //  App closed the connection before ending the request

static cchar *fastTypes[FAST_MAX + 1] = {
    "invalid", "begin", "abort", "end", "params", "stdin", "stdout", "stderr",
    "data", "get-values", "get-values-result", "unknown",
};

/*
    FastCGI app types
 */
#define FAST_RESPONDER        1             //  Supported web request responder
#define FAST_AUTHORIZER       2             //  Not supported
#define FAST_FILTER           3             //  Not supported

#define FAST_MAGIC            0x2671825C

/*
    Default constants. WARNING: this code does not yet support multiple requests per app
 */
#define FAST_MAX_APPS         1             //  Max of one app
#define FAST_MIN_APPS         0             //  Min of zero apps to keep running if idle
#define FAST_MAX_REQUESTS     MAXINT64      //  Max number of requests per app instance
#define FAST_MAX_MULTIPLEX    1             //  Max number of concurrent requests per app instance
#define FAST_MAX_ID           0x10000       //  Maximum request ID
#define FAST_PACKET_SIZE      8             //  Size of minimal FastCGI packet
#define FAST_MAX_RECORD       65528         //  Largest 8-byte aligned record content (16-bit length field)
#define FAST_KEEP_CONN        1             //  Flag to app to keep connection open

#define FAST_Q_SIZE           ((FAST_PACKET_SIZE + 65535 + 8) * 2)
#define FAST_MAX_WAITERS      256           //  Requests that may wait for an app per route, more get a 503

#define FAST_REQUEST_COMPLETE 0             //  End Request response status for request complete
#define FAST_CANT_MPX_CONN    1             //  Request rejected, FastCGI app cannot multiplex requests
#define FAST_OVERLOADED       2             //  Request rejected, app server is overloaded
#define FAST_UNKNOWN_ROLE     3             //  Request rejected, unknown role

#ifndef FAST_WAIT_TIMEOUT
#define FAST_WAIT_TIMEOUT     (10 * TPS)    //  Time to wait for a app
#endif

#ifndef FAST_CONNECT_TIMEOUT
#define FAST_CONNECT_TIMEOUT  (10 * TPS)    //  Time to wait for FastCGI to respond to a connect
#endif

#ifndef FAST_APP_TIMEOUT
#define FAST_APP_TIMEOUT      (300 * TPS)   //  Default inactivity time to preserve idle app
#endif

#ifndef FAST_STOP_GRACE
#define FAST_STOP_GRACE       (2 * TPS)     //  Time an app has to exit after SIGTERM before it is sent SIGKILL
#endif

#ifndef FAST_STOP_TIMEOUT
#define FAST_STOP_TIMEOUT     (10 * TPS)    //  Time at shutdown to wait for SIGKILL to take effect
#endif

#ifndef FAST_WATCHDOG_TIMEOUT
#define FAST_WATCHDOG_TIMEOUT (60 * TPS)    //  Frequency to check on idle apps and then prune them
#endif

/*
    Top level FastCGI structure per route
 */
typedef struct Fast {
    uint magic;                             //  Magic identifier
    cchar *endpoint;                        //  Proxy listening endpoint
    cchar *launch;                          //  Launch command
    int multiplex;                          //  Maximum number of requests to send to each FastCGI app
    int minApps;                            //  Minumum number of apps to maintain
    int maxApps;                            //  Maximum number of apps to spawn
    uint64 keep;                            //  Keep alive
    uint64 maxRequests;                     //  Maximum number of requests for launched apps before respawning
    MprTicks appTimeout;                    //  Timeout for an idle app to be maintained
    MprTicks waitTimeout;                   //  Time a request waits for an app to become available
    MprList *apps;                          //  List of active apps
    MprList *idleApps;                      //  Idle apps
    MprList *stopping;                      //  Apps sent SIGTERM and not yet reaped
    MprMutex *mutex;                        //  Multithread sync
    MprList *waiters;                       //  Requests waiting for an app, oldest first
    MprEvent *timer;                        //  Timer to check for idle apps
    cchar *ip;                              //  Listening IP address
    int port;                               //  Listening port
} Fast;

/*
    Per FastCGI app instance
 */
typedef struct FastApp {
    Fast *fast;                             // Parent pointer
    HttpTrace *trace;                       // Default tracing configuration
    MprTicks lastActive;                    // When last active
    MprSignal *signal;                      // Mpr signal handler for child death
    bool destroy;                           // Must destroy app
    bool destroyed;                         // App has been destroyed
    bool terminated;                        // App has been sent SIGTERM
    int inUse;                              // In use counter
    int pid;                                // Process ID of the FastCGI app
    uint64 nextID;                          // Next request ID for this app
    MprList *sockets;                       // Open sockets to apps
    MprList *requests;                      // Requests
    cchar *ip;                              // Bound IP address
    int port;                               // Bound listening port
    int exitStatus;                         // Child exit status, -1 until reaped
    bool noexec;                            // The launch program could not be executed
    MprTicks lastActivity;                  // Last I/O activity
} FastApp;

// Request states. A waiting request holds no worker thread: it is parked on Fast.waiters until an app frees.
#define FAST_REQ_NEW          0
#define FAST_REQ_WAITING      1             //  On Fast.waiters, no app
#define FAST_REQ_WAKING       2             //  Taken off Fast.waiters, a wake event will retry the acquire
#define FAST_REQ_CONNECTING   3             //  Has an app, no socket yet
#define FAST_REQ_ACTIVE       4             //  Connected and registered with the app
#define FAST_REQ_FAILED       5
#define FAST_REQ_CLOSED       6

/*
    Per FastCGI request instance. This is separate from the FastApp properties because the
    FastRequest executes on a different dispatcher.
 */
typedef struct FastRequest {
    Fast *fast;                             // Parent pointer
    FastApp *app;                           // Owning app
    MprSocket *socket;                      // I/O socket
    HttpStream *stream;                     // Owning client request stream
    HttpQueue *handlerq;                    // Handler queue whose queueData is this request
    HttpQueue *connWriteq;                  // Queue to write to the FastCGI app
    HttpQueue *connReadq;                   // Queue to hold read data from the FastCGI app
    HttpTrace *trace;                       // Default tracing configuration
    int id;                                 // FastCGI request ID - assigned from FastApp.nextID % FAST_MAX_ID
    bool eof;                               // Socket is closed
    bool ended;
    bool parsedHeaders;                     // Parsed the FastCGI app header response
    bool retried;                           // Sent again after its first app exited without answering
    bool hold;                              // Body of undeclared length is held until received
    bool deferred;                          // Open returned before the app connection was ready
    bool reconnected;                       // Tried another app after the first exited before connecting
    bool earlySuspended;                    // Read queue suspended while early packets are held
    int state;
    int backoff;                            // Delay in msec before the next connect attempt to a starting app
    MprTicks connectDeadline;               // When to stop trying to connect to a starting app
    MprEvent *timer;                        // Deadline for the wait for an app
    MprEvent *event;                        // Pending wake or connect retry event
    MprList *early;                         // Client body packets received before the app connection was ready
    MprOff earlyBytes;
    HttpQueue *readq;                       // Incoming queue that received early packets
    HttpPacket *headers;                    // Response output held until its header block is complete
    bool writeBlocked;                      // Socket is full of write data
    int eventMask;                          // Socket eventMask
    uint64 bytesRead;                       // Bytes read in response
    MprOff declaredLength;                  // Content-Length declared by the app, or negative if none
    MprOff bodyBytes;                       // Body bytes forwarded from the app to the client
    MprList *heldBody;                      // Body of undeclared length held until received, so PARAMS can follow
    MprOff heldBytes;                       // Bytes in heldBody
    MprIOVec iovec[ME_MAX_IOVEC];           // Write vector to the app, apart from the client connection's vector
    int ioIndex;                            // Next index into iovec
    MprOff ioCount;                         // Bytes in iovec
} FastRequest;

/*
    List of Fast instances
 */
static MprList *fasts;

/*********************************** Forwards *********************************/

static void addFastPacket(FastRequest *req, HttpPacket *packet);
static void addToFastVector(FastRequest *req, char *ptr, ssize bytes);
static void adjustFastVec(FastRequest *req, ssize written);
static void checkFastLength(FastRequest *req);
static Fast *allocFast(void);
static void fastTerminator(int state, int exitStrategy, int status);
static FastRequest *allocFastRequest(Fast *fast, HttpStream *stream);
static FastApp *acquireFastApp(Fast *fast, HttpStream *stream);
static void attachFastRequest(FastRequest *req, MprSocket *socket);
static FastApp *allocFastApp(Fast *fast, HttpStream *stream);
static void closeAppSockets(FastApp *app);
static cchar *buildFastArgs(FastApp *app, HttpStream *stream, int *argcp, cchar ***argvp);
static MprOff buildFastVec(HttpQueue *q);
static void fastCloseRequest(HttpQueue *q);
static int connectFastRequest(FastRequest *req);
static FastRequest *createFastRequest(Fast *fast, HttpStream *stream, HttpQueue *q);
static void fastConnectRetry(FastRequest *req, MprEvent *event);
static void fastWaitTimeout(FastRequest *req, MprEvent *event);
static void fastWakeRequest(FastRequest *req, MprEvent *event);
static bool parkFastRequest(FastRequest *req);
static void startFastRequest(FastRequest *req);
static void wakeFastWaiter(Fast *fast);
static void fastMaintenance(Fast *fast);
static MprSocket *getFastSocket(FastApp *app, bool *retry);
static void copyFastInner(HttpPacket *packet, cchar *key, cchar *value, cchar *prefix);
static void copyFastParams(HttpPacket *packet, MprJson *params, cchar *prefix);
static void copyFastVars(HttpPacket *packet, MprHash *vars, cchar *prefix);
static HttpPacket *createFastPacket(HttpQueue *q, int type, HttpPacket *packet);
static MprSocket *createListener(FastApp *app, HttpStream *stream);
static void enableFastConnector(FastRequest *req);
static int fastConnectDirective(MaState *state, cchar *key, cchar *value);
static void fastConnectorIO(FastRequest *req, MprEvent *event);
static void fastConnectorIncoming(HttpQueue *q, HttpPacket *packet);
static void fastConnectorIncomingService(HttpQueue *q);
static void fastConnectorOutgoingService(HttpQueue *q);
static void fastHandlerReapResponse(FastRequest *req);
static void fastHandlerCommsResponse(FastRequest *req);
static void fastHandlerClosedResponse(FastRequest *req);
static void fastHandlerLost(FastRequest *req, int type);
static void fastHandlerResponse(FastRequest *req, int type, HttpPacket *packet);
static void fastIncomingRequestPacket(HttpQueue *q, HttpPacket *packet);
static void freeFastPackets(HttpQueue *q, ssize bytes);
static Fast *getFast(HttpRoute *route);
static void releaseFastApp(Fast *fast, FastApp *app);
static int getListenPort(MprSocket *socket);
static void fastOutgoingService(HttpQueue *q);
static void idleSocketIO(MprSocket *sp, MprEvent *event);
static bool isIdleSocketAlive(MprSocket *sp);
static void killFastApp(FastApp *app);
static void killStuckFastApp(FastApp *app, MprEvent *event);
static void waitForFastApps(Fast *fast);
static void manageFast(Fast *fast, int flags);
static void manageFastApp(FastApp *app, int flags);
static void manageFastRequest(FastRequest *fastConnector, int flags);
static int fastOpenRequest(HttpQueue *q);
static void forwardFastBody(FastRequest *req, HttpPacket *packet);
static void prepFastRequestStart(HttpQueue *q);
static void prepFastRequestParams(HttpQueue *q);
static void putFastRecords(HttpQueue *q, int type, HttpPacket *packet);
static void reapSignalHandler(FastApp *app, MprSignal *sp);
static bool retryFastRequest(FastRequest *req);
static FastApp *startFastApp(Fast *fast, HttpStream *stream);

#if ME_DEBUG
static void fastInfo(void *ignored, MprSignal *sp);
#endif

/************************************* Code ***********************************/
/*
    Loadable module initialization
 */
PUBLIC int httpFastInit(Http *http, MprModule *module)
{
    HttpStage *handler, *connector;

    /*
        Add configuration file directives
     */
    maAddDirective("FastConnect", fastConnectDirective);

    /*
        Create FastCGI handler to respond to client requests
     */
    if ((handler = httpCreateHandler("fastHandler", module)) == 0) {
        return MPR_ERR_CANT_CREATE;
    }
    http->fastHandler = handler;
    handler->close = fastCloseRequest;
    handler->open = fastOpenRequest;
    handler->incoming = fastIncomingRequestPacket;
    handler->outgoingService = fastOutgoingService;

    /*
        Create FastCGI connector. The connector manages communication to the FastCGI application.
        The Fast handler is the head of the pipeline while the Fast connector is
        after the Http protocol and tailFilter.
     */
    if ((connector = httpCreateConnector("fastConnector", NULL)) == 0) {
        return MPR_ERR_CANT_CREATE;
    }
    http->fastConnector = connector;
    connector->incoming = fastConnectorIncoming;
    connector->incomingService = fastConnectorIncomingService;
    connector->outgoingService = fastConnectorOutgoingService;

    fasts = mprCreateList(0, 0);
    mprAddRoot(fasts);
    mprAddTerminator(fastTerminator);

#if ME_DEBUG
    mprAddRoot(mprAddSignalHandler(ME_SIGINFO, fastInfo, 0, 0, MPR_SIGNAL_AFTER));
#endif
    return 0;
}


/*
    Kill every launched FastCGI application on shutdown.

    A FastCGI application started via "FastConnect ... launch" is forked by this process but is not
    in its process group and is not killed with it. Without this it outlives the server and lingers
    holding the listening socket it inherited.
 */
static void fastTerminator(int state, int exitStrategy, int status)
{
    Fast    *fast;
    FastApp *app;
    int     next, nextApp;

    if (state < MPR_STOPPING) {
        return;
    }
    for (ITERATE_ITEMS(fasts, fast, next)) {
        lock(fast);
        for (ITERATE_ITEMS(fast->apps, app, nextApp)) {
            killFastApp(app);
        }
        for (ITERATE_ITEMS(fast->idleApps, app, nextApp)) {
            killFastApp(app);
        }
        unlock(fast);
        waitForFastApps(fast);
    }
}


/*
    Wait for apps sent SIGTERM to be reaped, sending SIGKILL to those that ignore it. Reap directly as
    SIGCHLD may not run.
 */
static void waitForFastApps(Fast *fast)
{
    FastApp  *app;
    MprTicks mark;
    int      i, killed;

    mark = mprGetTicks();
    killed = 0;
    for (;;) {
        lock(fast);
        for (i = mprGetListLength(fast->stopping) - 1; i >= 0; i--) {
            if ((app = mprGetItem(fast->stopping, i)) != 0) {
                reapSignalHandler(app, app->signal);
            }
        }
        if (mprGetListLength(fast->stopping) == 0) {
            unlock(fast);
            break;
        }
        if (!killed && mprGetElapsedTicks(mark) >= FAST_STOP_GRACE) {
            for (ITERATE_ITEMS(fast->stopping, app, i)) {
                killStuckFastApp(app, NULL);
            }
            killed = 1;
        }
        unlock(fast);
        if (mprGetElapsedTicks(mark) >= FAST_STOP_GRACE + FAST_STOP_TIMEOUT) {
            mprLog("fast error", 0, "Cannot stop FastCGI apps");
            break;
        }
        mprSleep(1);
    }
}


/*
    Open the fastHandler for a new client request
 */
static int fastOpenRequest(HttpQueue *q)
{
    HttpStream  *stream;
    HttpRx      *rx;
    HttpLimits  *limits;
    Fast        *fast;
    FastRequest *req;
    bool        hold;

    stream = q->stream;

    httpTrimExtraPath(stream);
    httpMapFile(stream);
    // A refused or unmapped document must not reach the app
    if (stream->error || stream->tx->filename == 0) {
        return MPR_ERR_CANT_OPEN;
    }

    /*
        Buffer unknown lengths and rewritten uploads so PARAMS describes the forwarded body, and small uploads so slow
        clients do not occupy an app.
     */
    rx = stream->rx;
    limits = stream->limits;
    hold = !rx->eof && (rx->length < 0 || rx->upload ||
        (limits->rxFormSize != HTTP_UNLIMITED && rx->length <= limits->rxFormSize));
    if (!hold) {
        httpCreateCGIParams(stream);
    }

    // Get or create the Fast instance for this route
    fast = getFast(rx->route);
    req = createFastRequest(fast, stream, q);
    req->hold = hold;
    if (hold) {
        return 0;
    }
    return connectFastRequest(req);
}


/*
    Acquire an app and dedicated socket, launching or waiting within limits, and register a request on it. The exit
    check and registration share the lock with the reap handler, so a later exit notifies the request. An app that
    exited first is retired and another tried once. Failures release the app.
 */
static int connectFastRequest(FastRequest *req)
{
    Fast       *fast;
    FastApp    *app;
    HttpStream *stream;
    MprSocket  *socket;
    bool       exited, noexec, retry;
    int        close;

    fast = req->fast;
    stream = req->stream;
    for (;;) {
        lock(fast);
        if (req->state == FAST_REQ_CLOSED || stream->error) {
            if (req->state == FAST_REQ_WAKING) {
                wakeFastWaiter(fast);
            }
            if (req->state != FAST_REQ_CLOSED) {
                req->state = FAST_REQ_FAILED;
            }
            unlock(fast);
            return MPR_ERR_CANT_CONNECT;
        }
        if (!req->app) {
            if ((app = acquireFastApp(fast, stream)) == 0) {
                if (!stream->error && parkFastRequest(req)) {
                    unlock(fast);
                    return 0;
                }
                req->state = FAST_REQ_FAILED;
                unlock(fast);
                if (!stream->error) {
                    httpError(stream, HTTP_CODE_SERVICE_UNAVAILABLE, "Too many requests waiting for a FastCGI app");
                }
                return MPR_ERR_CANT_CONNECT;
            }
            req->app = app;
            req->state = FAST_REQ_CONNECTING;
            req->backoff = 1;
            req->connectDeadline = mprGetTicks() + FAST_CONNECT_TIMEOUT;
            mprRemoveEvent(req->timer);
            req->timer = 0;
        }
        app = req->app;
        unlock(fast);

        socket = getFastSocket(app, &retry);

        lock(fast);
        noexec = app->noexec;
        exited = app->destroyed || app->exitStatus >= 0;
        if (socket && !exited) {
            attachFastRequest(req, socket);
            unlock(fast);
            startFastRequest(req);
            return 0;
        }
        if (!socket && retry && !exited && mprGetTicks() < req->connectDeadline) {
            // A launched app is still starting: retry from a timer rather than sleeping on this worker
            req->deferred = 1;
            req->event = mprCreateEvent(stream->dispatcher, "fast-connect", req->backoff, fastConnectRetry, req, 0);
            req->backoff = min(req->backoff * 2, 2000);
            unlock(fast);
            return 0;
        }
        if (exited) {
            app->destroy = 1;
        }
        mprCloseSocket(socket, 1);
        releaseFastApp(fast, app);
        req->app = 0;
        if (req->reconnected || noexec || !exited) {
            req->state = FAST_REQ_FAILED;
            unlock(fast);
            // A deferred request has unread input that nothing else will consume, so close the connection
            close = req->deferred ? HTTP_CLOSE : 0;
            if (noexec) {
                httpError(stream, close | HTTP_CODE_BAD_GATEWAY, "Cannot execute FastCGI program");
            } else if (exited) {
                httpError(stream, close | HTTP_CODE_BAD_GATEWAY, "FastCGI app exited before serving the request");
            } else {
                mprLog("fast error", 0, "Cannot connect to FastCGI at %s port %d", app->ip, app->port);
                httpError(stream, close | HTTP_CODE_INTERNAL_SERVER_ERROR, "Cannot connect to fast app: %d", errno);
            }
            return MPR_ERR_CANT_CONNECT;
        }
        req->reconnected = 1;
        unlock(fast);
    }
}


// Register the request with its app once the socket is connected. Called with lock(fast).
static void attachFastRequest(FastRequest *req, MprSocket *socket)
{
    FastApp *app;

    app = req->app;
    req->socket = socket;
    if (app->nextID >= MAXINT64) {
        app->nextID = 1;
    }
    req->id = app->nextID++ % FAST_MAX_ID;
    if (req->id == 0) {
        req->id = app->nextID++ % FAST_MAX_ID;
    }
    assert(req->id);
    req->state = FAST_REQ_ACTIVE;
    mprAddItem(app->requests, req);
}


// Send the request to the app, then feed it the body that arrived while the request waited.
static void startFastRequest(FastRequest *req)
{
    HttpQueue  *q;
    HttpPacket *packet;
    MprList    *early;
    int        next;

    q = req->handlerq;
    prepFastRequestStart(q);
    if (req->retried) {
        prepFastRequestParams(q);
        putFastRecords(q, FAST_STDIN, 0);
    } else if (req->hold) {
        req->heldBody = mprCreateList(0, 0);
    } else {
        prepFastRequestParams(q);
    }
    httpServiceQueue(req->connWriteq);
    enableFastConnector(req);

    if ((early = req->early) != 0) {
        req->early = 0;
        if (req->earlySuspended) {
            req->earlySuspended = 0;
            httpResumeQueue(req->readq, 0);
        }
        for (ITERATE_ITEMS(early, packet, next)) {
            fastIncomingRequestPacket(req->readq, packet);
        }
    }
}


// Caller holds lock(fast). A woken request that loses its slot returns to the front with its original deadline.
static bool parkFastRequest(FastRequest *req)
{
    Fast *fast;

    fast = req->fast;
    req->deferred = 1;
    if (req->state == FAST_REQ_WAKING) {
        mprInsertItemAtPos(fast->waiters, 0, req);
    } else {
        if (mprGetListLength(fast->waiters) >= FAST_MAX_WAITERS) {
            return 0;
        }
        mprAddItem(fast->waiters, req);
        req->timer = mprCreateEvent(req->stream->dispatcher, "fast-wait", fast->waitTimeout, fastWaitTimeout, req, 0);
    }
    req->state = FAST_REQ_WAITING;
    return 1;
}


// Caller holds lock(fast). Wake the oldest waiter on its own dispatcher so a launch uses its request data.
static void wakeFastWaiter(Fast *fast)
{
    FastRequest *req;

    if ((req = mprGetFirstItem(fast->waiters)) != 0) {
        mprRemoveItemAtPos(fast->waiters, 0);
        req->state = FAST_REQ_WAKING;
        req->event = mprCreateEvent(req->stream->dispatcher, "fast-wake", 0, fastWakeRequest, req, 0);
    }
}


static void fastWakeRequest(FastRequest *req, MprEvent *event)
{
    Fast *fast;

    fast = req->fast;
    lock(fast);
    if (req->state != FAST_REQ_WAKING) {
        unlock(fast);
        return;
    }
    req->event = 0;
    unlock(fast);
    connectFastRequest(req);
    httpServiceNetQueues(req->stream->net, 0);
}


static void fastConnectRetry(FastRequest *req, MprEvent *event)
{
    Fast *fast;

    fast = req->fast;
    lock(fast);
    if (req->state != FAST_REQ_CONNECTING) {
        unlock(fast);
        return;
    }
    req->event = 0;
    unlock(fast);
    connectFastRequest(req);
    httpServiceNetQueues(req->stream->net, 0);
}


static void fastWaitTimeout(FastRequest *req, MprEvent *event)
{
    Fast       *fast;
    HttpStream *stream;

    fast = req->fast;
    stream = req->stream;
    lock(fast);
    if (req->state != FAST_REQ_WAITING && req->state != FAST_REQ_WAKING) {
        unlock(fast);
        return;
    }
    mprRemoveItem(fast->waiters, req);
    mprRemoveEvent(req->event);
    if (req->state == FAST_REQ_WAKING) {
        //  Pass the free app on to the next request
        wakeFastWaiter(fast);
    }
    req->event = 0;
    req->timer = 0;
    req->state = FAST_REQ_FAILED;
    unlock(fast);
    mprLog("fast", 0, "Cannot acquire available fastCGI app for %s, running %d", stream->rx->route->pattern,
           mprGetListLength(fast->apps));
    httpError(stream, HTTP_CLOSE | HTTP_CODE_SERVICE_UNAVAILABLE, "Timed out waiting for a FastCGI app for route %s",
              stream->rx->route->pattern);
    httpServiceNetQueues(stream->net, 0);
}

/*
    Send a request again on a new app when its app exited or dropped the connection without answering (php-cgi at
    PHP_FCGI_MAX_REQUESTS). Only once, and only for a safe method with no body: the app may have acted on the request.
 */
static bool retryFastRequest(FastRequest *req)
{
    HttpStream *stream;
    HttpRx     *rx;
    HttpQueue  *q;
    Fast       *fast;
    FastApp    *app;

    stream = req->stream;
    rx = stream->rx;
    q = req->handlerq;
    if (req->retried || req->bytesRead > 0 || stream->tx->responded || !rx->eof || rx->bytesRead > 0 ||
            !(rx->flags & (HTTP_GET | HTTP_HEAD | HTTP_OPTIONS)) || q->queueData != req) {
        return 0;
    }
    httpLog(req->trace, "fast", "context", "msg:Retry request on another FastCGI app");

    fast = req->fast;
    app = req->app;
    lock(fast);
    mprRemoveItem(app->requests, req);
    mprCloseSocket(req->socket, 1);
    req->socket = 0;
    req->eof = 1;
    app->destroy = 1;
    releaseFastApp(fast, app);
    unlock(fast);

    // The new request reports its own failure
    req = createFastRequest(fast, stream, q);
    req->retried = 1;
    connectFastRequest(req);
    return 1;
}


/*
    Release an app and req when the request completes. This closes the connection to the FastCGI app.
    It will destroy the FastCGI app on errors.
 */
static void fastCloseRequest(HttpQueue *q)
{
    Fast        *fast;
    FastRequest *req;
    FastApp     *app;

    if ((req = q->queueData) == 0) {
        return;
    }
    fast = req->fast;
    app = req->app;

    lock(fast);
    if (req->state == FAST_REQ_WAITING) {
        mprRemoveItem(fast->waiters, req);
    } else if (req->state == FAST_REQ_WAKING) {
        wakeFastWaiter(fast);
    }
    req->state = FAST_REQ_CLOSED;
    mprRemoveEvent(req->timer);
    mprRemoveEvent(req->event);
    req->timer = req->event = 0;
    if (!app) {
        unlock(fast);
        return;
    }

    if (req->socket) {
        // Reuse sockets only after request completion to prevent replies reaching another request.
        if (!fast->keep || !req->ended) {
            mprCloseSocket(req->socket, 1);
        } else if (!(req->socket->flags & (MPR_SOCKET_EOF | MPR_SOCKET_DISCONNECTED))) {
            mprRemoveSocketHandler(req->socket);
            mprPushItem(app->sockets, req->socket);
            if (fast->keep) {
                mprAddSocketHandler(req->socket, MPR_READABLE, NULL, idleSocketIO, req->socket, 0);
            }
        }
        // The request may still be inside its own service routines, which must not reach a pooled socket
        req->socket = 0;
    }
    mprRemoveItem(app->requests, req);
    releaseFastApp(fast, app);
    unlock(fast);
}


// Called with lock(fast). On the last release, retire dead apps or return reusable apps to the idle list.
static void releaseFastApp(Fast *fast, FastApp *app)
{
    cchar *msg;

    if (--app->inUse <= 0) {
        if (mprRemoveItem(fast->apps, app) < 0) {
            httpLog(app->trace, "fast", "error", "msg:Cannot find app in list");
        }
        msg = "Release FastCGI app";
        if (app->pid) {
            if (fast->maxRequests < MAXINT64 && app->nextID >= fast->maxRequests) {
                app->destroy = 1;
            }
            if (app->destroy) {
                msg = "Kill FastCGI app";
                killFastApp(app);
            }
        }
        if (app->destroy || app->destroyed) {
            closeAppSockets(app);
        } else {
            mprAddItem(fast->idleApps, app);
            app->lastActive = mprGetTicks();
        }
        httpLog(app->trace, "fast", "context",
                "msg:%s, pid:%d, idle:%d, active:%d, destroy:%d, nextId:%lld",
                msg, app->pid, mprGetListLength(fast->idleApps), mprGetListLength(fast->apps),
                app->destroy, app->nextID);
    }
    wakeFastWaiter(fast);
}


static Fast *allocFast(void)
{
    Fast *fast;

    fast = mprAllocObj(Fast, manageFast);
    fast->magic = FAST_MAGIC;
    fast->apps = mprCreateList(0, 0);
    fast->idleApps = mprCreateList(0, 0);
    fast->stopping = mprCreateList(0, 0);
    fast->mutex = mprCreateLock();
    fast->waiters = mprCreateList(0, 0);
    fast->multiplex = FAST_MAX_MULTIPLEX;
    fast->maxRequests = FAST_MAX_REQUESTS;
    fast->minApps = FAST_MIN_APPS;
    fast->maxApps = FAST_MAX_APPS;
    fast->ip = sclone("127.0.0.1");
    fast->port = 0;
    fast->keep = 1;
    fast->appTimeout = FAST_APP_TIMEOUT;
    fast->waitTimeout = FAST_WAIT_TIMEOUT;
    mprAddItem(fasts, fast);
    fast->timer = mprCreateTimerEvent(NULL, "fast-watchdog", FAST_WATCHDOG_TIMEOUT, fastMaintenance, fast,
                                      MPR_EVENT_QUICK);
    return fast;
}


static void manageFast(Fast *fast, int flags)
{
    if (flags & MPR_MANAGE_MARK) {
        mprMark(fast->waiters);
        mprMark(fast->endpoint);
        mprMark(fast->idleApps);
        mprMark(fast->ip);
        mprMark(fast->launch);
        mprMark(fast->mutex);
        mprMark(fast->apps);
        mprMark(fast->stopping);
        mprMark(fast->timer);
    }
}


static void fastMaintenance(Fast *fast)
{
    FastApp  *app;
    MprTicks now;
    int      count, next;

    lock(fast);
    now = mprGetTicks();
    count = mprGetListLength(fast->apps) + mprGetListLength(fast->idleApps);

    /*
        Prune idle apps. Rely on the HTTP service timer to prune inactive requests, then the app will be returned to
           idleApps.
     */
    for (ITERATE_ITEMS(fast->idleApps, app, next)) {
        if (app->pid && app->destroy) {
            killFastApp(app);

        } else if (app->pid && ((now - app->lastActive) > fast->appTimeout)) {
            if (count-- > fast->minApps) {
                killFastApp(app);
            }
        }
    }
    unlock(fast);
}


/*
    Get the fast structure for a route and save in "extended". Allocate if required.
    One Fast instance is shared by all using the route.
 */
static Fast *getFast(HttpRoute *route)
{
    Fast *fast;

    if ((fast = route->extended) == 0) {
        mprGlobalLock();
        if ((fast = route->extended) == 0) {
            fast = route->extended = allocFast();
        }
        mprGlobalUnlock();
    }
    return fast;
}


/*
    POST/PUT incoming body data from the client destined for the CGI gateway. : For POST "form" requests,
    this will be called before the command is actually started.
 */
static void fastIncomingRequestPacket(HttpQueue *q, HttpPacket *packet)
{
    HttpStream  *stream;
    FastRequest *req;
    HttpPacket  *held;
    int         next, type;

    assert(q);
    assert(packet);
    stream = q->stream;

    if ((req = q->queueData) == 0) {
        return;
    }
    if (req->state != FAST_REQ_ACTIVE) {
        // startFastRequest forwards queued packets once the app connects
        if (req->state == FAST_REQ_FAILED || req->state == FAST_REQ_CLOSED) {
            return;
        }
        if (!req->early) {
            req->early = mprCreateList(0, 0);
        }
        req->readq = q;
        req->earlyBytes += httpGetPacketLength(packet);
        if (req->hold && req->state == FAST_REQ_NEW) {
            // The held body has no flow control. Apply the form limit until the entire body arrives
            if (stream->limits->rxFormSize != HTTP_UNLIMITED && req->earlyBytes > stream->limits->rxFormSize) {
                if (!stream->error) {
                    httpLimitError(stream, HTTP_CLOSE | HTTP_CODE_LENGTH_REQUIRED,
                        "Body of undeclared length exceeds %lld bytes. Send a Content-Length",
                        (int64) stream->limits->rxFormSize);
                }
                mprClearList(req->early);
                return;
            }
            mprAddItem(req->early, packet);
            if (packet->flags & HTTP_PACKET_END) {
                if (stream->error || connectFastRequest(req) < 0) {
                    mprClearList(req->early);
                    httpFinalizeInput(stream);
                }
            }
            return;
        }
        mprAddItem(req->early, packet);
        if (req->earlyBytes >= FAST_Q_SIZE && !req->earlySuspended) {
            req->earlySuspended = 1;
            httpSuspendQueue(q);
        }
        return;
    }
    type = FAST_STDIN;
    if (packet->flags & HTTP_PACKET_END) {
        /* End of input */
        httpFinalizeInput(stream);
        //  HTTP/2 bodies have no declared length to fall short of
        if (stream->rx->remainingContent > 0 && stream->net->protocol < 2) {
            httpError(stream, HTTP_CODE_BAD_REQUEST, "Client supplied insufficient body data");
            type = FAST_ABORT_REQUEST;
            packet = httpCreateDataPacket(0);
        }
    }
    if (req->heldBody) {
        if (!(packet->flags & HTTP_PACKET_END)) {
            // The held body has no flow control, so it is bounded. Larger bodies must declare a length
            req->heldBytes += httpGetPacketLength(packet);
            if (stream->limits->rxFormSize != HTTP_UNLIMITED && req->heldBytes > stream->limits->rxFormSize) {
                if (!stream->error) {
                    httpLimitError(stream, HTTP_CLOSE | HTTP_CODE_LENGTH_REQUIRED,
                        "Body of undeclared length exceeds %lld bytes. Send a Content-Length",
                        (int64) stream->limits->rxFormSize);
                }
                mprClearList(req->heldBody);
            } else {
                mprAddItem(req->heldBody, packet);
            }
            return;
        }
        if (stream->error) {
            req->heldBody = 0;
            putFastRecords(q, FAST_ABORT_REQUEST, httpCreateDataPacket(0));
            return;
        }
        httpCreateCGIParams(stream);
        prepFastRequestParams(q);
        for (ITERATE_ITEMS(req->heldBody, held, next)) {
            putFastRecords(q, FAST_STDIN, held);
        }
        req->heldBody = 0;
    }
    putFastRecords(q, type, packet);

    /*
        Body packets bypass the read queue, so the generic room test never throttles. Suspend the read queue while the
        app is behind; fastConnectorOutgoingService resumes it as the connection drains.
     */
    if (req->socket && req->connWriteq->count >= req->connWriteq->max) {
        httpSuspendQueue(q);
    }
}


static void fastOutgoingService(HttpQueue *q)
{
    HttpPacket  *packet;
    FastRequest *req;

    req = q->queueData;

    for (packet = httpGetPacket(q); packet; packet = httpGetPacket(q)) {
        if (!httpWillNextQueueAcceptPacket(q, packet)) {
            httpPutBackPacket(q, packet);
            return;
        }
        httpPutPacketToNext(q, packet);
    }
    if (req && !(req->eventMask & MPR_READABLE)) {
        enableFastConnector(req);
    }
}


static void fastHandlerReapResponse(FastRequest *req)
{
    fastHandlerLost(req, FAST_REAP);
}


static void fastHandlerCommsResponse(FastRequest *req)
{
    fastHandlerLost(req, FAST_COMMS_ERROR);
}


static void fastHandlerClosedResponse(FastRequest *req)
{
    fastHandlerLost(req, FAST_APP_CLOSED);
}


// Report an app lost before completing a request. Runs on the request's dispatcher, without the fast lock.
static void fastHandlerLost(FastRequest *req, int type)
{
    Fast    *fast;
    HttpNet *net;
    bool    registered;

    fast = req->fast;
    lock(fast);
    registered = mprLookupItem(req->app->requests, req) >= 0;
    unlock(fast);
    if (!registered) {
        // Closed before this event ran, so the stream may now serve another request
        return;
    }
    net = req->stream->net;
    fastHandlerResponse(req, type, NULL);
    httpServiceNetQueues(net, 0);
}


/*
    Handle response messages from the FastCGI app
 */
static void fastHandlerResponse(FastRequest *req, int type, HttpPacket *packet)
{
    HttpStream *stream;
    HttpRx     *rx;
    MprBuf     *buf;
    uint       appStatus;
    int        i, protoStatus;

    stream = req->stream;

    if (stream->state <= HTTP_STATE_BEGIN || stream->rx->route == NULL) {
        /* Request already complete and stream has been recycled (prepared for next request) */
        return;
    }
    if ((type == FAST_COMMS_ERROR || type == FAST_REAP || type == FAST_APP_CLOSED) && retryFastRequest(req)) {
        return;
    }
    if (type == FAST_COMMS_ERROR) {
        httpError(stream, HTTP_ABORT | HTTP_CODE_COMMS_ERROR, "FastRequest: comms error");

    } else if (type == FAST_APP_CLOSED) {
        httpError(stream, HTTP_CODE_BAD_GATEWAY, "FastCGI app closed the connection before ending the request");

    } else if (type == FAST_REAP) {
        // The app died before answering
        if (req->app && req->app->noexec) {
            httpError(stream, HTTP_CODE_BAD_GATEWAY, "Cannot execute FastCGI program");
        } else {
            httpError(stream, HTTP_ABORT | HTTP_CODE_COMMS_ERROR, "FastRequest: process killed error");
        }

    } else if (type == FAST_END_REQUEST && packet) {
        if (httpGetPacketLength(packet) < 8) {
            httpError(stream, HTTP_CODE_BAD_GATEWAY, "FastCGI bad request end packet");
            return;
        }
        buf = packet->content;
        rx = stream->rx;

        for (appStatus = 0, i = 0; i < 4; i++) {
            appStatus = (appStatus << 8) | ((uint) mprGetCharFromBuf(buf) & 0xFF);
        }
        protoStatus = mprGetCharFromBuf(buf);
        mprAdjustBufStart(buf, 3);

        if (protoStatus == FAST_REQUEST_COMPLETE) {
            httpLogStream(stream, "rx.fast", "context", "msg:Request complete, id:%d, status:%u", req->id, appStatus);
            req->ended = 1;

        } else if (protoStatus == FAST_CANT_MPX_CONN) {
            httpError(stream, HTTP_CODE_BAD_GATEWAY, "FastCGI cannot multiplex requests %s", rx->uri);
            return;

        } else if (protoStatus == FAST_OVERLOADED) {
            httpError(stream, HTTP_CODE_SERVICE_UNAVAILABLE, "FastCGI overloaded %s", rx->uri);
            return;

        } else if (protoStatus == FAST_UNKNOWN_ROLE) {
            httpError(stream, HTTP_CODE_BAD_GATEWAY, "FastCGI unknown role %s", rx->uri);
            return;
        }
        httpLogStream(stream, "rx.fast.eof", "detail", "msg:FastCGI end request, id:%d", req->id);
        if (!req->parsedHeaders && req->headers) {
            packet = req->headers;
            req->headers = 0;
            if (!maParseCgiResponse(stream, packet->content, "FastCGI", 1, NULL, &req->declaredLength)) {
                return;
            }
            req->parsedHeaders = 1;
            forwardFastBody(req, packet);
        }
        checkFastLength(req);
        httpFinalizeOutput(stream);

    } else if (type == FAST_STDOUT && packet) {
        if (!req->parsedHeaders) {
            // The header block may span records, so hold the output until it is complete
            if (req->headers) {
                httpJoinPacket(req->headers, packet);
                packet = req->headers;
            }
            if (!maParseCgiResponse(stream, packet->content, "FastCGI", 0, NULL, &req->declaredLength)) {
                req->headers = (stream->error || stream->tx->finalizedOutput) ? 0 : packet;
                return;
            }
            req->headers = 0;
            req->parsedHeaders = 1;
        }
        forwardFastBody(req, packet);
    }
}


static void forwardFastBody(FastRequest *req, HttpPacket *packet)
{
    HttpStream *stream;

    stream = req->stream;
    //  A redirect or error has replaced the app's response, so its body must not follow on the connection
    if (!stream->tx->finalizedOutput && httpGetPacketLength(packet) > 0) {
        req->bodyBytes += httpGetPacketLength(packet);
        if (req->declaredLength >= 0 && req->bodyBytes > req->declaredLength) {
            /* Overrun. Do not forward bytes the framing statement does not cover */
            checkFastLength(req);
            return;
        }
        httpPutForService(stream->writeq, packet, HTTP_SCHEDULE_QUEUE);
        httpServiceQueue(stream->writeq);
    }
}


/*
    Reconcile the declared Content-Length against the body bytes produced. The declared value frames the response, so a
    disagreement would put bytes on the wire that do not match it.
 */
static void checkFastLength(FastRequest *req)
{
    HttpStream *stream;

    stream = req->stream;
    if (req->declaredLength < 0 || req->bodyBytes == req->declaredLength) {
        return;
    }
    if (stream->error || stream->tx->finalizedOutput) {
        return;
    }
    httpLogStream(stream, "rx.fast.error", "error",
            "msg:FastCGI Content-Length mismatch, declared:%lld, sent:%lld", req->declaredLength, req->bodyBytes);
    httpError(stream, HTTP_CLOSE | HTTP_CODE_BAD_GATEWAY, "FastCGI response length mismatch");
}


/************************************************ FastApp
 ***************************************************************/
/*
    The FastApp represents the connection to a single FastCGI app instance
 */
static FastApp *allocFastApp(Fast *fast, HttpStream *stream)
{
    FastApp *app;

    app = mprAllocObj(FastApp, manageFastApp);
    app->fast = fast;
    app->trace = stream->net->trace;
    app->requests = mprCreateList(0, 0);
    app->sockets = mprCreateList(0, 0);
    app->port = fast->port;
    app->ip = fast->ip;
    app->exitStatus = -1;

    /*
        The requestID must start at 1 by spec
     */
    app->nextID = 1;
    return app;
}


static void closeAppSockets(FastApp *app)
{
    MprSocket *socket;
    int       next;

    for (ITERATE_ITEMS(app->sockets, socket, next)) {
        mprCloseSocket(socket, 1);
    }
}


static void manageFastApp(FastApp *app, int flags)
{
    if (flags & MPR_MANAGE_MARK) {
        mprMark(app->fast);
        mprMark(app->signal);
        mprMark(app->sockets);
        mprMark(app->requests);
        mprMark(app->trace);
        mprMark(app->ip);
    }
}


static FastApp *acquireFastApp(Fast *fast, HttpStream *stream)
{
    FastApp *app;
    int     next;

    /*
        Locate a FastApp to serve the request. Use an idle app first, else start a new app if under the limits, else use
        an app with spare multiplex capacity. Returns null if none is available or starting failed (stream has
        an error).
     */
    for (ITERATE_ITEMS(fast->idleApps, app, next)) {
        if (app->destroy || app->destroyed) {
            continue;
        }
        mprRemoveItemAtPos(fast->idleApps, next - 1);
        mprAddItem(fast->apps, app);
        break;
    }
    if (!app) {
        if (mprGetListLength(fast->apps) < fast->maxApps) {
            if ((app = startFastApp(fast, stream)) != 0) {
                mprAddItem(fast->apps, app);
            }
        } else {
            // Reserve the app during selection as connection and registration happen after unlocking
            for (ITERATE_ITEMS(fast->apps, app, next)) {
                if (!app->destroy && !app->destroyed && app->inUse < fast->multiplex) {
                    break;
                }
            }
        }
    }
    if (app) {
        app->lastActive = mprGetTicks();
        app->inUse++;
    }
    return app;
}

/*
    Start a new FastCGI app process. Called with lock(fast)
 */
static FastApp *startFastApp(Fast *fast, HttpStream *stream)
{
    FastApp   *app;
    MprSocket *listen;
    cchar     **argv, *command;
    int       argc, execErrno;

#if KEEP
    cchar **envv;
    int   count;
#endif

    app = allocFastApp(fast, stream);

    if (fast->launch) {
        if ((command = buildFastArgs(app, stream, &argc, &argv)) == 0) {
            httpError(stream, HTTP_CODE_NOT_FOUND, "Cannot find Fast app command");
            return NULL;
        }
#if KEEP
        /*
            Build environment variables. Currently use only the server env vars.
         */
        count = mprGetHashLength(stream->rx->svars);
        if ((envv = mprAlloc((count + 2) * sizeof(char*))) != 0) {
            count = prepFastEnv(stream, envv, stream->rx->svars);
        }
#endif
        httpLog(app->trace, "fast", "context", "msg:Start FastCGI app, command:%s", command);

        if ((listen = createListener(app, stream)) == NULL) {
            return NULL;
        }
        if (!app->signal) {
            app->signal = mprAddSignalHandler(SIGCHLD, reapSignalHandler, app, NULL, MPR_SIGNAL_BEFORE);
        }
        /*
            Confirm exec succeeded before connecting: the child inherits the listening socket, so connect can
            succeed even if exec fails.
         */
        app->pid = maLaunchProgram(command, argv, NULL, listen->fd, FAST_DEBUG, &execErrno);

        // Close without a shutdown as this is duped for the child
        close(listen->fd);
        listen->fd = -1;

        if (app->pid < 0) {
            app->pid = 0;
            mprRemoveSignalHandler(app->signal);
            app->signal = 0;
            if (!execErrno) {
                httpError(stream, HTTP_CODE_INTERNAL_SERVER_ERROR, "Cannot start FastCGI program");
                return NULL;
            }

            mprLog("error fast", 0, "Cannot execute FastCGI program \"%s\": %s. Check the FastConnect "
                   "launch path exists and is executable.", command, strerror(execErrno));
            app->noexec = 1;
            app->destroyed = 1;
        } else {
            httpLog(app->trace, "fast", "context", "msg:FastCGI started app, command:%s, pid:%d", command,
                    app->pid);
        }
    }
    return app;
}


/*
    Build the command arguments for the FastCGI app
 */
static cchar *buildFastArgs(FastApp *app, HttpStream *stream, int *argcp, cchar ***argvp)
{
    Fast   *fast;
    HttpRx *rx;
    HttpTx *tx;
    cchar  *actionProgram, *mimeType;
    char   **argv;

    fast = app->fast;
    rx = stream->rx;
    tx = stream->tx;
    actionProgram = 0;

    if (fast->launch && fast->launch[0]) {
        if (mprMakeArgv(fast->launch, (cchar***) &argv, 0) != 1) {
            mprLog("fast error", 0, "Cannot parse FastCGI launch command %s", fast->launch);
            return 0;
        }
        actionProgram = argv[0];

    } else if (tx->ext) {
        // Action is keyed by MIME type, so resolve the extension to one first
        mimeType = mprLookupMime(rx->route->mimeTypes, tx->ext);
        actionProgram = mprGetMimeProgram(rx->route->mimeTypes, mimeType);
    }
    /*
        Launch with no request-derived arguments: the app is reused across requests and arguments may change the
        listening endpoint. Request data goes through FCGI_PARAMS.
     */
    argv = mprAlloc(2 * sizeof(char*));
    argv[0] = sclone(actionProgram ? actionProgram : tx->filename);
    argv[1] = 0;
    *argcp = 1;
    *argvp = (cchar**) argv;
    return argv[0];
}


/*
    Proxy process has died, so reap the status and inform relevant streams.
    WARNING: this may be called before all the data has been read from the socket, so we must not set eof = 1 here.
    WARNING: runs on the MPR dispatcher. Everyting must be "fast" locked.
 */
static void reapSignalHandler(FastApp *app, MprSignal *sp)
{
    Fast        *fast;
    FastRequest *req;
    int         next, status;

    fast = app->fast;

    lock(fast);
    if (app->pid > 0 && waitpid(app->pid, &status, WNOHANG) == app->pid) {
        app->exitStatus = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        httpLog(app->trace, "fast", app->exitStatus == 0 ? "context" : "error",
                "msg:FastCGI exited, pid:%d, status:%d", app->pid, app->exitStatus);
        if (app->signal) {
            mprRemoveSignalHandler(app->signal);
            app->signal = 0;
        }
        if (mprLookupItem(app->fast->idleApps, app) >= 0) {
            mprRemoveItem(app->fast->idleApps, app);
        }
        mprRemoveItem(app->fast->stopping, app);
        app->destroyed = 1;
        app->pid = 0;
        closeAppSockets(app);

        /*
            Notify all requests on their dispatcher. Delay 10 msec in case a program without keep alive exits before the
            response is read.
         */
        for (ITERATE_ITEMS(app->requests, req, next)) {
            mprCreateLocalEvent(req->stream->dispatcher, "fast-reap", 10, fastHandlerReapResponse, req, 0);
        }
    }
    unlock(fast);
}


/*
    Kill the FastCGI app due to error or maxRequests limit being exceeded. An app that ignores SIGTERM is sent SIGKILL
    after the grace period.
 */
static void killFastApp(FastApp *app)
{
    lock(app->fast);
    if (app->pid && !app->terminated) {
        httpLog(app->trace, "fast", "context", "msg:Kill FastCGI process, pid:%d", app->pid);
        kill(app->pid, SIGTERM);
        app->destroyed = 1;
        app->terminated = 1;
        mprAddItem(app->fast->stopping, app);
        mprCreateEvent(NULL, "fast-kill", FAST_STOP_GRACE, killStuckFastApp, app, MPR_EVENT_QUICK);
    }
    unlock(app->fast);
}


// The app has not been reaped since it was sent SIGTERM
static void killStuckFastApp(FastApp *app, MprEvent *event)
{
    lock(app->fast);
    if (app->pid > 0) {
        httpLog(app->trace, "fast", "error", "msg:FastCGI process ignored SIGTERM, pid:%d", app->pid);
        kill(app->pid, SIGKILL);
    }
    unlock(app->fast);
}


/*
    Create a socket connection to the FastCGI app. Retry if the FastCGI is not yet ready.
 */
static MprSocket *getFastSocket(FastApp *app, bool *retry)
{
    MprSocket *socket;

    *retry = 0;
    while ((socket = mprPopItem(app->sockets)) != 0) {
        mprRemoveSocketHandler(socket);
        if (socket->flags & (MPR_SOCKET_EOF | MPR_SOCKET_DISCONNECTED) || !isIdleSocketAlive(socket)) {
            mprCloseSocket(socket, 0);
            continue;
        }
        return socket;
    }
    if (app->destroyed) {
        return 0;
    }
    httpLog(app->trace, "fast.rx", "request", "FastCGI connect, ip:%s, port:%d", app->ip, app->port);
    socket = mprCreateSocket();
    if (mprConnectSocket(socket, app->ip, app->port, MPR_SOCKET_NODELAY) == 0) {
        return socket;
    }
    // Wait only for a launched app that is starting. An external app that refuses a connection is down
    *retry = app->fast->launch && app->exitStatus < 0;
    return 0;
}

/*
    Add the FastCGI spec packet header to the packet->prefix
    See the spec at https://github.com/fast-cgi/spec/blob/master/spec.md
 */
static HttpPacket *createFastPacket(HttpQueue *q, int type, HttpPacket *packet)
{
    FastRequest *req;
    uchar       *buf;
    ssize       len, pad;

    req = q->queueData;
    if (!packet) {
        packet = httpCreateDataPacket(0);
    }
    len = mprGetBufLength(packet->content);
    assert(len <= FAST_MAX_RECORD);

    packet->prefix = mprCreateBuf(16, 16);
    buf = (uchar*) packet->prefix->start;
    *buf++ = FAST_VERSION;
    *buf++ = type;

    assert(req->id);
    *buf++ = (uchar) (req->id >> 8);
    *buf++ = (uchar) (req->id & 0xFF);

    *buf++ = (uchar) (len >> 8);
    *buf++ = (uchar) (len & 0xFF);

    /*
        Use 8 byte padding alignment
     */
    pad = (len % 8) ? (8 - (len % 8)) : 0;
    assert(pad < 8);

    if (pad > 0 && packet->content) {
        if (mprGetBufSpace(packet->content) < pad) {
            mprGrowBuf(packet->content, pad);
        }
        memset(packet->content->end, 0, (size_t) pad);
        mprAdjustBufEnd(packet->content, pad);
    }
    *buf++ = (uchar) pad;
    *buf = 0;
    mprAdjustBufEnd(packet->prefix, 8);

    httpLog(req->trace, "tx.fast", "packet", "msg:FastCGI tx packet, type:%s, id:%d, length:%zd", fastTypes[type],
            req->id, len);
    return packet;
}


static void prepFastRequestStart(HttpQueue *q)
{
    HttpPacket  *packet;
    FastRequest *req;
    uchar       *buf;

    req = q->queueData;
    packet = httpCreateDataPacket(16);
    buf = (uchar*) packet->content->start;
    *buf++ = 0;
    *buf++ = FAST_RESPONDER;
    *buf++ = req->fast->keep ? FAST_KEEP_CONN : 0;

    // Reserved bytes
    memset(buf, 0, 5);
    mprAdjustBufEnd(packet->content, 8);
    httpPutForService(req->connWriteq, createFastPacket(q, FAST_BEGIN_REQUEST, packet), HTTP_SCHEDULE_QUEUE);
}


static void prepFastRequestParams(HttpQueue *q)
{
    FastRequest *req;
    HttpStream  *stream;
    HttpPacket  *packet;
    HttpRx      *rx;

    req = q->queueData;
    stream = q->stream;
    rx = stream->rx;

    if (!maCheckCgiParamNames(stream, rx->params, rx->route->envPrefix)) {
        putFastRecords(q, FAST_ABORT_REQUEST, httpCreateDataPacket(0));
        return;
    }

    packet = httpCreateDataPacket(stream->limits->headerSize);
    packet->data = req;

    //  This is an Apache compatible hack for PHP 5.3
    //  mprAddKey(rx->headers, "REDIRECT_STATUS", itos(HTTP_CODE_MOVED_TEMPORARILY));

    copyFastParams(packet, rx->params, rx->route->envPrefix);
    copyFastVars(packet, rx->svars, "");
    copyFastVars(packet, rx->headers, "HTTP_");

    putFastRecords(q, FAST_PARAMS, packet);
    putFastRecords(q, FAST_PARAMS, 0);
}


/* Split content into 16-bit FastCGI records; only the final record keeps the end-of-input flag. */
static void putFastRecords(HttpQueue *q, int type, HttpPacket *packet)
{
    FastRequest *req;
    HttpPacket  *tail;

    req = q->queueData;
    while (packet && httpGetPacketLength(packet) > FAST_MAX_RECORD) {
        tail = httpSplitPacket(packet, FAST_MAX_RECORD);
        packet->flags &= ~HTTP_PACKET_END;
        httpPutForService(req->connWriteq, createFastPacket(q, type, packet), HTTP_SCHEDULE_QUEUE);
        packet = tail;
    }
    httpPutForService(req->connWriteq, createFastPacket(q, type, packet), HTTP_SCHEDULE_QUEUE);
}


/************************************************ FastRequest
 ***********************************************************/
/*
    Setup the request. Must be called locked.
 */
static FastRequest *allocFastRequest(Fast *fast, HttpStream *stream)
{
    FastRequest *req;

    req = mprAllocObj(FastRequest, manageFastRequest);
    req->stream = stream;
    req->declaredLength = -1;
    req->trace = stream->trace;
    req->fast = fast;

    req->connReadq = httpCreateQueue(stream->net, stream, HTTP->fastConnector, HTTP_QUEUE_RX, 0);
    req->connWriteq = httpCreateQueue(stream->net, stream, HTTP->fastConnector, HTTP_QUEUE_TX, 0);

    req->connReadq->max = FAST_Q_SIZE;
    req->connWriteq->max = FAST_Q_SIZE;

    req->connReadq->queueData = req;
    req->connWriteq->queueData = req;
    req->connReadq->pair = req->connWriteq;
    req->connWriteq->pair = req->connReadq;
    return req;
}


static FastRequest *createFastRequest(Fast *fast, HttpStream *stream, HttpQueue *q)
{
    FastRequest *req;

    req = allocFastRequest(fast, stream);
    req->handlerq = q;
    q->queueData = q->pair->queueData = req;
    return req;
}

static void manageFastRequest(FastRequest *req, int flags)
{
    if (flags & MPR_MANAGE_MARK) {
        mprMark(req->fast);
        mprMark(req->app);
        mprMark(req->connReadq);
        mprMark(req->socket);
        mprMark(req->stream);
        mprMark(req->handlerq);
        mprMark(req->trace);
        mprMark(req->connWriteq);
        mprMark(req->headers);
        mprMark(req->heldBody);
        mprMark(req->timer);
        mprMark(req->event);
        mprMark(req->early);
        mprMark(req->readq);
    }
}


static void fastConnectorIncoming(HttpQueue *q, HttpPacket *packet)
{
    FastRequest *req;

    req = q->queueData;
    httpPutForService(req->connWriteq, packet, HTTP_SCHEDULE_QUEUE);
}


/*
    Parse an incoming response packet from the FastCGI app
 */
static void fastConnectorIncomingService(HttpQueue *q)
{
    FastRequest *req;
    FastApp     *app;
    HttpPacket  *packet, *tail;
    MprBuf      *buf;
    ssize       contentLength, len, padLength;
    int         requestID, type, version;

    req = q->queueData;
    app = req->app;
    app->lastActive = mprGetTicks();

    while ((packet = httpGetPacket(q)) != 0) {
        buf = packet->content;

        if (mprGetBufLength(buf) < FAST_PACKET_SIZE) {
            // Insufficient data
            httpPutBackPacket(q, packet);
            break;
        }
        version = mprGetCharFromBuf(buf);
        type = mprGetCharFromBuf(buf);
        requestID = (mprGetCharFromBuf(buf) << 8) | (mprGetCharFromBuf(buf) & 0xFF);

        contentLength = (mprGetCharFromBuf(buf) << 8) | (mprGetCharFromBuf(buf) & 0xFF);
        padLength = mprGetCharFromBuf(buf);
        /* reserved */ (void) mprGetCharFromBuf(buf);
        len = contentLength + padLength;

        if (version != FAST_VERSION) {
            app->destroy = 1;
            httpError(req->stream, HTTP_CLOSE | HTTP_CODE_BAD_GATEWAY, "Bad FastCGI response version");
            break;
        }
        if (type <= 0 || type > FAST_MAX) {
            app->destroy = 1;
            httpError(req->stream, HTTP_CLOSE | HTTP_CODE_BAD_GATEWAY, "Bad FastCGI record type: %d", type);
            break;
        }
        if (type != FAST_STDOUT && type != FAST_STDERR && type != FAST_END_REQUEST) {
            app->destroy = 1;
            httpError(req->stream, HTTP_CLOSE | HTTP_CODE_BAD_GATEWAY, "Unexpected FastCGI record type: %d", type);
            break;
        }
        if (requestID != req->id) {
            app->destroy = 1;
            httpError(req->stream, HTTP_CLOSE | HTTP_CODE_BAD_GATEWAY, "FastCGI record for request %d, expected %d",
                      requestID, req->id);
            break;
        }
        if (contentLength < 0 || contentLength > 65535) {
            app->destroy = 1;
            httpError(req->stream, HTTP_CLOSE | HTTP_CODE_BAD_GATEWAY, "Bad FastCGI content length");
            break;
        }
        if (padLength < 0 || padLength > 255) {
            app->destroy = 1;
            httpError(req->stream, HTTP_CLOSE | HTTP_CODE_BAD_GATEWAY, "Bad FastCGI pad length");
            break;
        }
        if (mprGetBufLength(buf) < len) {
            // Insufficient data
            mprAdjustBufStart(buf, -FAST_PACKET_SIZE);
            httpPutBackPacket(q, packet);
            break;
        }
        packet->type = type;

        httpLog(req->trace, "rx.fast", "packet", "msg:FastCGI rx packet, type:%s, id:%d, length:%zd, padding %zd",
                fastTypes[type], requestID, len, padLength);

        /*
            Split extra data off this packet
         */
        if ((tail = httpSplitPacket(packet, len)) != 0) {
            httpPutBackPacket(q, tail);
        }
        if (padLength) {
            // Discard padding
            mprAdjustBufEnd(packet->content, -padLength);
        }
        if (type == FAST_STDOUT || type == FAST_END_REQUEST) {
            fastHandlerResponse(req, type, packet);

        } else if (type == FAST_STDERR) {
            // Log and discard stderr
            httpLog(app->trace, "fast", "error", "msg:FastCGI stderr, uri:%s, error:%s",
                    req->stream->rx->uri, mprBufToString(packet->content));
        }
    }
}


/*
    Handle IO events on the network
 */
static void fastConnectorIO(FastRequest *req, MprEvent *event)
{
    Fast       *fast;
    HttpNet    *net;
    HttpPacket *packet;
    ssize      nbytes;
    bool       closed;

    fast = req->fast;
    net = req->stream->net;
    closed = 0;

    if (req->eof) {
        // Network connection to client has been destroyed
        return;
    }
    if (event->mask & MPR_WRITABLE) {
        httpServiceQueue(req->connWriteq);
    }
    if (event->mask & MPR_READABLE) {
        lock(fast);
        if (req->socket) {
            packet = httpCreateDataPacket(ME_PACKET_SIZE);
            nbytes = mprReadSocket(req->socket, mprGetBufEnd(packet->content), ME_PACKET_SIZE);
            req->eof = mprIsSocketEof(req->socket);
            if (nbytes > 0) {
                req->bytesRead += nbytes;
                mprAdjustBufEnd(packet->content, nbytes);
                httpJoinPacketForService(req->connReadq, packet, 0);
                httpServiceQueue(req->connReadq);
            }
            // Closed without ending the request: the app crashed or dropped the connection
            if (req->eof && !req->ended) {
                req->app->destroy = 1;
                closed = 1;
            }
        }
        unlock(fast);
    }
    if (closed) {
        mprCreateLocalEvent(req->stream->dispatcher, "fast-closed", 0, fastHandlerClosedResponse, req, 0);
    }
    req->app->lastActivity = net->http->now;

    httpServiceNetQueues(net, 0);

    if (!req->eof) {
        enableFastConnector(req);
    }
}


/*
    Detect FastCGI closing the idle socket
 */
static void idleSocketIO(MprSocket *sp, MprEvent *event)
{
    mprCloseSocket(sp, 0);
}


// An idle connection has nothing to read. Readable means the app closed it or exited
static bool isIdleSocketAlive(MprSocket *sp)
{
    char    byte;
    ssize   rc;

    rc = recv(sp->fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    return rc < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
}


static void enableFastConnector(FastRequest *req)
{
    MprSocket  *sp;
    HttpStream *stream;
    int        eventMask;

    lock(req->fast);
    sp = req->socket;
    stream = req->stream;

    if (sp && !req->eof && !(sp->flags & MPR_SOCKET_CLOSED)) {
        eventMask = 0;
        if (req->connWriteq->count > 0) {
            eventMask |= MPR_WRITABLE;
        }
        /*
            We always ingest from the connector and packets are queued at the fastHandler head writeq.
         */
        if (stream->writeq->count < stream->writeq->max) {
            eventMask |= MPR_READABLE;
        }
        if (eventMask) {
            if (sp->handler == 0) {
                mprAddSocketHandler(sp, eventMask, stream->dispatcher, fastConnectorIO, req, 0);
            } else {
                mprWaitOn(sp->handler, eventMask);
            }
        } else if (sp->handler) {
            mprWaitOn(sp->handler, eventMask);
        }
        req->eventMask = eventMask;
    }
    unlock(req->fast);
}


/*
    Send request and post body data to the fastCGI app
 */
static void fastConnectorOutgoingService(HttpQueue *q)
{
    Fast        *fast;
    FastApp     *app;
    FastRequest *req, *cp;
    ssize       written;
    int         errCode, next;

    req = q->queueData;
    app = req->app;
    fast = app->fast;
    app->lastActive = mprGetTicks();

    if (req->eof || req->socket == 0) {
        return;
    }
    lock(fast);
    req->writeBlocked = 0;

    while (q->first || req->ioIndex) {
        if (req->ioIndex == 0 && buildFastVec(q) <= 0) {
            freeFastPackets(q, 0);
            break;
        }
        written = mprWriteSocketVector(req->socket, req->iovec, req->ioIndex);
        if (written < 0) {
            errCode = mprGetError();
            if (errCode == EAGAIN || errCode == EWOULDBLOCK) {
                /*  Socket full, wait for an I/O event */
                req->writeBlocked = 1;
                break;
            }
            mprSetSocketEof(req->socket, 1);
            req->eof = 1;
            app->destroy = 1;
            httpLog(req->app->trace, "fast", "error", "msg:Write error, errno:%d", errCode);

            for (ITERATE_ITEMS(app->requests, cp, next)) {
                mprCreateLocalEvent(cp->stream->dispatcher, "fast-comms", 0, fastHandlerCommsResponse, cp, 0);
            }
            break;

        } else if (written > 0) {
            freeFastPackets(q, written);
            adjustFastVec(req, written);

        } else {
            /* Socket full */
            break;
        }
    }
    req->app->lastActivity = q->net->http->now;

    // Resume reading the request body now the app has taken what was queued
    if (q->count < q->max && httpIsQueueSuspended(req->stream->readq)) {
        httpResumeQueue(req->stream->readq, 0);
    }
    enableFastConnector(req);
    unlock(fast);
}


/*
    Build the IO vector. Return the count of bytes to be written. Return -1 for EOF.
 */
static MprOff buildFastVec(HttpQueue *q)
{
    FastRequest *req;
    HttpPacket  *packet;

    req = q->queueData;
    /*
        Examine each packet and accumulate as many packets into the I/O vector as possible. Leave the packets on
        the queue for now, they are removed after the IO is complete for the entire packet.
     */
    for (packet = q->first; packet; packet = packet->next) {
        if (req->ioIndex >= (ME_MAX_IOVEC - 2)) {
            break;
        }
        if (httpGetPacketLength(packet) > 0 || packet->prefix) {
            addFastPacket(req, packet);
        }
    }
    return req->ioCount;
}


/*
    Add a packet to the io vector. Return the number of bytes added to the vector.
 */
static void addFastPacket(FastRequest *req, HttpPacket *packet)
{
    assert(req->ioIndex < (ME_MAX_IOVEC - 2));

    if (packet->prefix && mprGetBufLength(packet->prefix) > 0) {
        addToFastVector(req, mprGetBufStart(packet->prefix), mprGetBufLength(packet->prefix));
    }
    if (packet->content && mprGetBufLength(packet->content) > 0) {
        addToFastVector(req, mprGetBufStart(packet->content), mprGetBufLength(packet->content));
    }
}


/*
    Add one entry to the io vector
 */
static void addToFastVector(FastRequest *req, char *ptr, ssize bytes)
{
    assert(bytes > 0);

    req->iovec[req->ioIndex].start = ptr;
    req->iovec[req->ioIndex].len = bytes;
    req->ioCount += bytes;
    req->ioIndex++;
}


static void freeFastPackets(HttpQueue *q, ssize bytes)
{
    HttpPacket *packet;
    ssize      len;

    assert(q->count >= 0);
    assert(bytes >= 0);

    while ((packet = q->first) != 0) {
        if (packet->flags & HTTP_PACKET_END) {
            ;
        } else if (bytes > 0) {
            if (packet->prefix) {
                len = mprGetBufLength(packet->prefix);
                len = min(len, bytes);
                mprAdjustBufStart(packet->prefix, len);
                bytes -= len;
                /* Prefixes don't count in the q->count. No need to adjust */
                if (mprGetBufLength(packet->prefix) == 0) {
                    /* Ensure the prefix is not resent if all the content is not sent */
                    packet->prefix = 0;
                }
            }
            if (packet->content) {
                len = mprGetBufLength(packet->content);
                len = min(len, bytes);
                mprAdjustBufStart(packet->content, len);
                bytes -= len;
                q->count -= len;
                assert(q->count >= 0);
            }
        }
        if ((packet->flags & HTTP_PACKET_END) || (httpGetPacketLength(packet) == 0 && !packet->prefix)) {
            /* Done with this packet - consume it */
            httpGetPacket(q);
        } else {
            /* Packet still has data to be written */
            break;
        }
    }
}


/*
    Clear entries from the IO vector that have actually been transmitted. Support partial writes.
 */
static void adjustFastVec(FastRequest *req, ssize written)
{
    MprIOVec *iovec;
    ssize    len;
    int      i, j;

    if (written == req->ioCount) {
        req->ioIndex = 0;
        req->ioCount = 0;
    } else {
        /*
            Partial write of an vector entry. Need to copy down the unwritten vector entries.
         */
        req->ioCount -= written;
        assert(req->ioCount >= 0);
        iovec = req->iovec;
        for (i = 0; i < req->ioIndex; i++) {
            len = iovec[i].len;
            if (written < len) {
                iovec[i].start += written;
                iovec[i].len -= written;
                break;
            } else {
                written -= len;
            }
        }
        /*
            Compact the vector
         */
        for (j = 0; i < req->ioIndex; ) {
            iovec[j++] = iovec[i++];
        }
        req->ioIndex = j;
    }
}


/*
    FastCGI encoding of strings
 */
static void encodeFastLen(MprBuf *buf, cchar *s)
{
    ssize len;

    len = slen(s);
    if (len <= 127) {
        mprPutCharToBuf(buf, (uchar) len);
    } else {
        mprPutCharToBuf(buf, (uchar) (((len >> 24) & 0x7f) | 0x80));
        mprPutCharToBuf(buf, (uchar) ((len >> 16) & 0xff));
        mprPutCharToBuf(buf, (uchar) ((len >> 8) & 0xff));
        mprPutCharToBuf(buf, (uchar) (len & 0xff));
    }
}


/*
    FastCGI encoding of names and values. Used to send params.
 */
static void encodeFastName(HttpPacket *packet, cchar *name, cchar *value)
{
    MprBuf *buf;

    buf = packet->content;
    encodeFastLen(buf, name);
    encodeFastLen(buf, value);
    mprPutStringToBuf(buf, name);
    mprPutStringToBuf(buf, value);
}


static void copyFastInner(HttpPacket *packet, cchar *key, cchar *value, cchar *prefix)
{
    FastRequest *req;
    cchar       *name;

    req = packet->data;
    name = maMakeCgiVarName(prefix, key);
    /*
        FastCGI params become environment variables in the application, so the names a CGI child must not receive are
        unsafe here too. See httpIsCgiVarBlocked().
     */
    if (httpIsCgiVarBlocked(name)) {
        httpLog(req->trace, "tx.fast", "detail", "msg:Dropped unsafe FastCGI env, key:%s", name);
        return;
    }
    httpLog(req->trace, "tx.fast", "detail", "msg:FastCGI env, key:%s, value:%s", name,
            httpIsRedactedHeader(name) ? "[redacted]" : value);
    encodeFastName(packet, name, value);
}


static void copyFastVars(HttpPacket *packet, MprHash *vars, cchar *prefix)
{
    FastRequest *req;
    MprKey      *kp;
    cchar       *value;

    req = packet->data;
    for (ITERATE_KEYS(vars, kp)) {
        if ((value = kp->data) == 0) {
            continue;
        }
        if (vars == req->stream->rx->headers) {
            // Exclude hop-by-hop headers and underscore names that alias hyphenated variables
            if (httpIsHopByHopHeader(kp->key) || httpIsCgiHeaderBlocked(kp->key)) {
                continue;
            }
            if (scaselessmatch(kp->key, "cookie") && (value = maGetGatewayCookies(req->stream, value)) == 0) {
                continue;
            }
        }
        copyFastInner(packet, kp->key, value, prefix);
    }
}


static void copyFastParams(HttpPacket *packet, MprJson *params, cchar *prefix)
{
    FastRequest *req;
    MprJson     *param;
    cchar       *name;
    int         i;

    req = packet->data;
    for (ITERATE_JSON(params, param, i)) {
        // A parameter may not take the name of a variable the server defines, whatever the prefix
        name = maMakeCgiVarName(prefix, param->name);
        if (httpIsCgiParamBlocked(req->stream, name)) {
            httpLog(req->trace, "tx.fast", "detail", "msg:Dropped parameter naming a server variable, key:%s", name);
            continue;
        }
        copyFastInner(packet, param->name, param->value, prefix);
    }
}


static int fastConnectDirective(MaState *state, cchar *key, cchar *value)
{
    Fast  *fast;
    cchar *endpoint, *args, *ip;
    char  *option, *ovalue, *tok;
    int   port;

    fast = getFast(state->route);

    if (!maTokenize(state, value, "%S ?*", &endpoint, &args)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    fast->endpoint = endpoint;
    if (mprParseSocketAddress(fast->endpoint, &fast->ip, &fast->port, NULL, 0) < 0) {
        mprLog("fast", 0, "Cannot parse listening endpoint");
        return MPR_ERR_BAD_SYNTAX;
    }
    if (args) {
        for (option = maGetNextArg(sclone(args), &tok); option; option = maGetNextArg(tok, &tok)) {
            option = ssplit(option, " =\t,", &ovalue);
            ovalue = strim(ovalue, "\"'", MPR_TRIM_BOTH);

            if (smatch(option, "maxRequests")) {
                fast->maxRequests = httpGetNumber(ovalue);
                if (fast->maxRequests < 1) {
                    fast->maxRequests = 1;
                }
            } else
            if (smatch(option, "launch")) {
                fast->launch = sclone(httpExpandRouteVars(state->route, ovalue));

            } else if (smatch(option, "keep")) {
                if (ovalue == NULL || smatch(ovalue, "true")) {
                    fast->keep = 1;
                } else if (smatch(ovalue, "false")) {
                    fast->keep = 0;
                } else {
                    fast->keep = httpGetNumber(ovalue);
                }

            } else if (smatch(option, "max")) {
                fast->maxApps = httpGetInt(ovalue);
                if (fast->maxApps < 1) {
                    fast->maxApps = 1;
                }

            } else if (smatch(option, "min")) {
                fast->minApps = httpGetInt(ovalue);
                if (fast->minApps < 1) {
                    fast->minApps = 0;
                }

            } else if (smatch(option, "multiplex")) {
                fast->multiplex = httpGetInt(ovalue);
                if (fast->multiplex < 1) {
                    fast->multiplex = 1;
                }

            } else if (smatch(option, "timeout")) {
                fast->appTimeout = httpGetTicks(ovalue);
                if (fast->appTimeout < (30 * TPS)) {
                    fast->appTimeout = 30 * TPS;
                }

            } else if (smatch(option, "wait")) {
                fast->waitTimeout = httpGetTicks(ovalue);
                if (fast->waitTimeout < TPS) {
                    fast->waitTimeout = TPS;
                }
            } else {
                mprLog("fast error", 0, "Unknown FastCGI option %s", option);
                return MPR_ERR_BAD_SYNTAX;
            }
        }
    }
    if (fast->port == 0 && !fast->launch) {
        mprLog("fast error", 0, "FastConnect %s needs a port unless the app is launched", fast->endpoint);
        return MPR_ERR_BAD_SYNTAX;
    }
    // A launched app inherits this listening socket. Require an address to avoid binding every interface
    if (fast->launch && (fast->ip == 0 || *fast->ip == '\0' || smatch(fast->ip, "*"))) {
        mprLog("fast error", 0, "FastConnect %s launch needs an explicit address, such as 127.0.0.1:%d",
            fast->endpoint, fast->port);
        return MPR_ERR_BAD_SYNTAX;
    }
    /*
        Pre-test the endpoint
     */
    if (mprParseSocketAddress(fast->endpoint, &ip, &port, NULL, 9128) < 0) {
        mprLog("fast error", 0, "Cannot bind FastCGI app address: %s", fast->endpoint);
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


/*
    Create listening socket that is passed to the FastCGI app (and then closed after forking)
 */
static MprSocket *createListener(FastApp *app, HttpStream *stream)
{
    Fast      *fast;
    MprSocket *listen;
    int       flags;

    fast = app->fast;

    listen = mprCreateSocket();

    /*
        Port may be zero in which case a dynamic port number is used. If port specified and max > 1, then must reruse
           port.
     */
    flags = MPR_SOCKET_BLOCK | MPR_SOCKET_NODELAY | MPR_SOCKET_INHERIT;
    if (fast->multiplex > 1 && fast->port) {
        flags |= MPR_SOCKET_REUSE_PORT;
    }
    if (mprListenOnSocket(listen, fast->ip, fast->port, flags) == SOCKET_ERROR) {
        if (mprGetError() == EADDRINUSE) {
            httpLog(app->trace, "fast", "error",
                    "msg:Cannot open listening socket for FastCGI. Already bound, address:%s, port:%d",
                    fast->ip ? fast->ip : "*", fast->port);
        } else {
            httpLog(app->trace, "fast", "error", "msg:Cannot open listening socket for FastCGI, address:%s port:%d",
                    fast->ip ? fast->ip : "*", fast->port);
        }
        httpError(stream, HTTP_CODE_INTERNAL_SERVER_ERROR, "Cannot create listening endpoint");
        return NULL;
    }
    app->ip = fast->ip;
    if (fast->port == 0) {
        app->port = getListenPort(listen);
    } else {
        app->port = fast->port;
    }
    httpLog(app->trace, "fast", "context", "msg:Listening for FastCGI, endpoint: %s, port:%d",
            (app->ip && *app->ip) ? app->ip : "*", app->port);
    return listen;
}


static int getListenPort(MprSocket *socket)
{
    struct sockaddr_in sin;
    socklen_t          len;

    len = sizeof(sin);
    if (getsockname(socket->fd, (struct sockaddr*) &sin, &len) < 0) {
        return MPR_ERR_CANT_FIND;
    }
    return ntohs(sin.sin_port);
}


#if KEEP
static int prepFastEnv(HttpStream *stream, cchar **envv, MprHash *vars)
{
    HttpRoute *route;
    MprKey    *kp;
    cchar     *canonical;
    char      *cp;
    int       index = 0;

    route = stream->rx->route;

    for (ITERATE_KEYS(vars, kp)) {
        if (kp->data) {
            cp = sjoin(kp->key, "=", kp->data, NULL);
            if (stream->rx->route->flags & HTTP_ROUTE_ENV_ESCAPE) {
                //  This will escape: "&;`'\"|*?~<>^()[]{}$\\\n" and also on windows \r%
                cp = mprEscapeCmd(cp, 0);
            }
            envv[index] = cp;
            for (; *cp != '='; cp++) {
                if (*cp == '-') {
                    *cp = '_';
                } else {
                    *cp = toupper((uchar) * cp);
                }
            }
            index++;
        }
    }
    canonical = route->canonical ? httpUriToString(route->canonical, 0) : route->host->defaultEndpoint->ip;
    envv[index++] = sfmt("FCGI_WEB_SERVER_ADDRS=%s", canonical);
    envv[index] = 0;
#if UNUSED || 1
    int i;
    for (i = 0; i < index; i++) {
        print("ENV[%d] = %s", i, envv[i]);
    }
#endif
    return index;
}
#endif


#if ME_DEBUG
static void fastInfo(void *ignored, MprSignal *sp)
{
    Fast        *fast;
    FastApp     *app;
    FastRequest *req;
    Http        *http;
    HttpHost    *host;
    HttpRoute   *route;
    HttpStream  *stream;
    int         nextHost, nextRoute, nextApp, nextReq;

    http = HTTP;
    print("\nFast Report:");
    for (ITERATE_ITEMS(http->hosts, host, nextHost)) {
        for (ITERATE_ITEMS(host->routes, route, nextRoute)) {
            if ((fast = route->extended) == 0 || fast->magic != FAST_MAGIC) {
                continue;
            }
            print("\nRoute %-40s ip %s:%d", route->pattern, fast->ip, fast->port);
            for (ITERATE_ITEMS(fast->apps, app, nextApp)) {
                print("\n    App free sockets %d, requests %d, ip %s:%d\n",
                      app->sockets->length, app->requests->length, app->ip, app->port);
                for (ITERATE_ITEMS(app->requests, req, nextReq)) {
                    stream = req->stream;
                    print(
                        "        Req %p ID %d, socket %p flags 0x%x, req eof %d, state %d, finalized output %d, input %d, bytes %d, error %d, netMask 0x%x reqMask 0x%x",
                        req, (int) req->id, req->socket, req->socket->flags, req->eof, stream->state,
                        stream->tx->finalizedOutput, stream->tx->finalizedInput, (int) req->bytesRead, stream->error,
                        stream->net->eventMask, req->eventMask);
                }
            }
        }
    }
}
#endif

#endif /* ME_COM_FAST */

/*
    Copyright (c) Embedthis Pty Ltd. All Rights Reserved.
    This software is distributed under a commercial license. Consult the LICENSE.md
    distributed with this software for full details and copyrights.
 */
