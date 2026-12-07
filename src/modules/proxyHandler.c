/*
    proxyHandler.c -- Proxy handler

    The proxy modules supports launching backend applications and connecting to pre-existing applications.
    It will multiplex multiple simultaneous requests to one or more apps.

    <Route /proxy>
        Reset pipeline
        CanonicalName https://example.com
        SetHandler proxyHandler
        Prefix /proxy
        ProxyConnect 127.0.0.1:9991 launch="program args" min=0 max=2 maxRequests=unlimited timeout=5mins
           multiplex=unlimited
 # min/max are number of proxies to keep
    </Route>

    Copyright (c) All Rights Reserved. See copyright notice at the bottom of the file.
 */

/*********************************** Includes *********************************/

#include    "appweb.h"

#if ME_COM_PROXY && ME_UNIX_LIKE
/************************************ Locals ***********************************/

#define PROXY_DEBUG            0             //  For debugging (keeps files open in Proxy for debug output)

/*
    Default constants
 */
#define PROXY_MAX_PROXIES      1             //  Max of one proxy
#define PROXY_MIN_PROXIES      0             //  Min of zero proxies to keep running if inactive
#define PROXY_MAX_REQUESTS     MAXINT64      //  Max number of requests per proxy instance
#define PROXY_MAX_MULTIPLEX    1             //  Max number of concurrent requests per proxy instance
#define PROXY_PACKET_SIZE      8             //  Size of minimal Proxy packet

#define PROXY_Q_SIZE           ((PROXY_PACKET_SIZE + 65535 + 8) * 2)
#define PROXY_MAX_WAITERS      256           //  Requests that may wait for an app per route, more get a 503

#ifndef PROXY_WAIT_TIMEOUT
#define PROXY_WAIT_TIMEOUT     (10 * TPS)    //  Time to wait for a proxy
#endif

#ifndef PROXY_CONNECT_TIMEOUT
#define PROXY_CONNECT_TIMEOUT  (10 * TPS)    //  Time to wait for Proxy to respond to a connect
#endif

#ifndef PROXY_PROXY_TIMEOUT
#define PROXY_PROXY_TIMEOUT    (300 * TPS)   //  Default inactivity time to preserve idle proxy
#endif

#ifndef PROXY_STOP_GRACE
#define PROXY_STOP_GRACE       (2 * TPS)     //  Time an app has to exit after SIGTERM before it is sent SIGKILL
#endif

#ifndef PROXY_STOP_TIMEOUT
#define PROXY_STOP_TIMEOUT     (10 * TPS)    //  Time at shutdown to wait for SIGKILL to take effect
#endif

#ifndef PROXY_WATCHDOG_TIMEOUT
#define PROXY_WATCHDOG_TIMEOUT (60 * TPS)    //  Frequence to check on idle proxies
#endif

#define PROXY_MAGIC            0x71629A03


/*
    Top level Proxy structure per route
 */
typedef struct Proxy {
    uint magic;                             //  Magic identifier
    cchar *endpoint;                        //  App listening endpoint
    cchar *launch;                          //  Launch path
    cchar *name;                            //  Proxy name
    int multiplex;                          //  Maximum number of requests to send to each app
    int minApps;                            //  Minumum number of proxies to maintain
    int maxApps;                            //  Maximum number of proxies to spawn
    uint64 maxRequests;                     //  Maximum number of requests for launched apps before respawning
    MprTicks proxyTimeout;                  //  Timeout for an idle proxy to be maintained
    MprList *apps;                          //  List of active apps
    MprList *idleApps;                      //  Idle apps
    MprList *stopping;                      //  Apps sent SIGTERM and not yet reaped
    MprMutex *mutex;                        //  Multithread sync
    MprList *waiters;                       //  Requests waiting for an app, oldest first
    MprTicks waitTimeout;                   //  Time a request waits for an app to become available
    HttpLimits *limits;                     //  Proxy connection limits
    MprSsl *ssl;                            //  SSL configuration
    MprEvent *timer;                        //  Timer to check for idle apps
    HttpTrace *trace;                       //  Tracing object for proxy side trace
    cchar *ip;                              //  Listening IP address
    int port;                               //  Listening port
    int protocol;                           //  HTTP/1 or HTTP/2 protocol
} Proxy;

/*
    Per app instance
 */
typedef struct ProxyApp {
    Proxy *proxy;                           // Parent proxy pointer
    HttpTrace *trace;                       // Default tracing configuration
    MprTicks lastActive;                    // When last active
    MprSignal *signal;                      // Mpr signal handler for child death
    bool destroy;                           // Must destroy app
    bool destroyed;                         // App has been destroyed
    bool terminated;                        // App has been sent SIGTERM
    int inUse;                              // In use counter
    int pid;                                // Process ID of the app
    int seqno;                              // App seqno for trace
    uint64 nextID;                          // Next request ID for this app
    MprList *networks;                      // Open network connections
    MprList *parking;                       // Networks to pool once their current IO event completes
    MprList *requests;                      // Current requests
} ProxyApp;

// Request states. A waiting request holds no worker thread: it is parked on Proxy.waiters until an app frees.
#define PROXY_REQ_NEW          0
#define PROXY_REQ_WAITING      1            //  On Proxy.waiters, no app
#define PROXY_REQ_WAKING       2            //  Taken off Proxy.waiters, a wake event will retry the acquire
#define PROXY_REQ_CONNECTING   3            //  Has an app, no network yet
#define PROXY_REQ_ACTIVE       4            //  Connected to the backend
#define PROXY_REQ_FAILED       5
#define PROXY_REQ_CLOSED       6

/*
    Per request instance
 */
typedef struct ProxyRequest {
    Proxy *proxy;                           // Parent proxy pointer
    ProxyApp *app;                          // Owning app
    HttpStream *stream;                     // Client request stream
    HttpNet *proxyNet;                      // Network to the proxy backend
    HttpStream *proxyStream;                // Stream to the proxy backend for the current request
    HttpTrace *trace;                       // Default tracing configuration
    MprList *held;                          // Client bytes held until the backend accepts an upgrade
    int upgrade;                            // PROXY_UPGRADE_* state of a client upgrade request
    int state;
    int backoff;                            // Delay in msec before the next connect attempt to a starting app
    bool deferred;                          // Open returned before the backend connection was ready
    bool hold;                              // Body is held until complete before a backend is acquired
    bool earlySuspended;                    // Read queue suspended while early packets are held
    MprTicks connectDeadline;               // When to stop trying to connect to a starting app
    MprEvent *timer;                        // Deadline for the wait for an app
    MprEvent *event;                        // Pending wake or connect retry event
    MprList *early;                         // Client body packets received before the backend was connected
    MprOff earlyBytes;
    HttpQueue *readq;                       // Incoming queue that received early packets
} ProxyRequest;

#define PROXY_UPGRADE_NONE     0
#define PROXY_UPGRADE_PENDING  1            // Upgrade requested, the backend has not answered
#define PROXY_UPGRADE_SWITCHED 2
#define PROXY_UPGRADE_REFUSED  3            // The backend did not switch, further client bytes are discarded

/*
    List of proxies
 */
 static MprList *proxies;

/*********************************** Forwards *********************************/

static Proxy *allocProxy(HttpRoute *route);
static void proxyTerminator(int state, int exitStrategy, int status);
static ProxyApp *allocProxyApp(Proxy *proxy);
static ProxyRequest *allocProxyRequest(Proxy *proxy, HttpStream *stream);
static ProxyApp *acquireProxyApp(Proxy *proxy, HttpStream *stream, bool *failed);
static int connectProxyRequest(ProxyRequest *req);
static bool parkProxyRequest(ProxyRequest *req);
static void proxyConnectRetry(ProxyRequest *req, MprEvent *event);
static void proxyWaitTimeout(ProxyRequest *req, MprEvent *event);
static void proxyWakeRequest(ProxyRequest *req, MprEvent *event);
static void startProxyRequest(ProxyRequest *req);
static void wakeProxyWaiter(Proxy *proxy);
static void closeAppNetworks(ProxyApp *app);
static Proxy *getProxy(HttpRoute *route);
static HttpNet *getProxyNetwork(ProxyApp *app, MprDispatcher *dispatcher, bool *retry);
static void killProxyApp(ProxyApp *app);
static void killStuckProxyApp(ProxyApp *app, MprEvent *event);
static void waitForProxyApps(Proxy *proxy);
static void manageProxy(Proxy *proxy, int flags);
static void manageProxyApp(ProxyApp *app, int flags);
static void manageProxyRequest(ProxyRequest *proxyRequest, int flags);
static void proxyAbortRequest(ProxyRequest *req);
static void proxyCloseRequest(HttpQueue *q);
static int proxyCloseConfigDirective(MaState *state, cchar *key, cchar *value);
static int proxyConfigDirective(MaState *state, cchar *key, cchar *value);
static int proxyConnectDirective(MaState *state, cchar *key, cchar *value);
static void proxyFrontNotifier(HttpStream *stream, int event, int arg);
static void proxyIO(HttpNet *net, int event);
static int proxyLogDirective(MaState *state, cchar *key, cchar *value);
static int proxyOpenRequest(HttpQueue *q);
static int proxyTraceDirective(MaState *state, cchar *key, cchar *value);
static HttpStream *proxyCreateStream(ProxyRequest *req);
static void proxyClientIncoming(HttpQueue *q, HttpPacket *packet);
static void proxyClientOutgoingService(HttpQueue *q);
static void proxyBackNotifier(HttpStream *stream, int event, int arg);
static void proxyDeath(ProxyApp *app, MprSignal *sp);
static void proxyStartRequest(HttpQueue *q);
static void proxyStreamIncoming(HttpQueue *q);
static void proxyStreamOutgoing(HttpQueue *q);
static ProxyApp *startProxyApp(Proxy *proxy, HttpStream *stream);
static void proxyMaintenance(Proxy *proxy);
static void parkProxyNetwork(ProxyApp *app, HttpNet *net);
static void proxyIdleIO(HttpNet *net, MprEvent *event);
static void releaseProxyApp(Proxy *proxy, ProxyApp *app);
static bool isConnectionListed(cchar *connection, cchar *key);
static void resolveUpgrade(ProxyRequest *req, bool switched);
static void transferClientHeaders(HttpStream *stream, HttpStream *proxyStream);
static void transferProxyHeaders(HttpStream *proxyStream, HttpStream *stream);

#if ME_DEBUG
static void proxyInfo(void *ignored, MprSignal *sp);
#endif

/************************************* Code ***********************************/
/*
    Loadable module initialization
 */
PUBLIC int httpProxyInit(Http *http, MprModule *module)
{
    HttpStage *handler;

    /*
        Add configuration file directives
     */
    maAddDirective("</ProxyConfig", proxyCloseConfigDirective);
    maAddDirective("<ProxyConfig", proxyConfigDirective);
    maAddDirective("ProxyConnect", proxyConnectDirective);
    maAddDirective("ProxyLog", proxyLogDirective);
    maAddDirective("ProxyTrace", proxyTraceDirective);

    /*
        Create Proxy handler to respond to client requests
     */
    if ((handler = httpCreateHandler("proxyHandler", module)) == 0) {
        return MPR_ERR_CANT_CREATE;
    }
    http->proxyHandler = handler;
    handler->close = proxyCloseRequest;
    handler->open = proxyOpenRequest;
    handler->start = proxyStartRequest;
    handler->incoming = proxyClientIncoming;
    handler->outgoingService = proxyClientOutgoingService;

    proxies = mprCreateList(0, 0);
    mprAddRoot(proxies);
    mprAddTerminator(proxyTerminator);

#if ME_DEBUG
    mprAddRoot(mprAddSignalHandler(ME_SIGINFO, proxyInfo, 0, 0, MPR_SIGNAL_AFTER));
#endif
    return 0;
}


/*
    Kill every launched proxy application on shutdown.

    A proxy application started via "ProxyConnect ... launch=" is forked by this process but is not
    in its process group and is not killed with it. Without this it outlives the server, holds its
    listening port, and the next server start finds the address in use.
 */
static void proxyTerminator(int state, int exitStrategy, int status)
{
    Proxy    *proxy;
    ProxyApp *app;
    int      next, nextApp;

    if (state < MPR_STOPPING) {
        return;
    }
    for (ITERATE_ITEMS(proxies, proxy, next)) {
        lock(proxy);
        for (ITERATE_ITEMS(proxy->apps, app, nextApp)) {
            killProxyApp(app);
        }
        for (ITERATE_ITEMS(proxy->idleApps, app, nextApp)) {
            killProxyApp(app);
        }
        unlock(proxy);
        waitForProxyApps(proxy);
    }
}


/*
    Wait for apps sent SIGTERM to be reaped, sending SIGKILL to those that ignore it. Reap directly as SIGCHLD may
    not run.
 */
static void waitForProxyApps(Proxy *proxy)
{
    ProxyApp *app;
    MprTicks mark;
    int      i, killed;

    mark = mprGetTicks();
    killed = 0;
    for (;;) {
        lock(proxy);
        for (i = mprGetListLength(proxy->stopping) - 1; i >= 0; i--) {
            if ((app = mprGetItem(proxy->stopping, i)) != 0) {
                proxyDeath(app, app->signal);
            }
        }
        if (mprGetListLength(proxy->stopping) == 0) {
            unlock(proxy);
            break;
        }
        if (!killed && mprGetElapsedTicks(mark) >= PROXY_STOP_GRACE) {
            for (ITERATE_ITEMS(proxy->stopping, app, i)) {
                killStuckProxyApp(app, NULL);
            }
            killed = 1;
        }
        unlock(proxy);
        if (mprGetElapsedTicks(mark) >= PROXY_STOP_GRACE + PROXY_STOP_TIMEOUT) {
            mprLog("proxy error", 0, "Cannot stop proxy apps");
            break;
        }
        mprSleep(1);
    }
}


/*
    Open the proxyHandler for a new client request
 */
static int proxyOpenRequest(HttpQueue *q)
{
    HttpStream   *stream;
    HttpRx       *rx;
    Proxy        *proxy;
    ProxyRequest *req;

    stream = q->stream;

#if ME_HTTP_WEB_SOCKETS
    if (scaselessmatch(stream->rx->upgrade, "websocket") && !httpWebSocketOriginPermitted(stream, stream->rx->route)) {
        httpError(stream, HTTP_CLOSE | HTTP_CODE_FORBIDDEN, "WebSocket origin not permitted");
        return MPR_ERR_CANT_OPEN;
    }
#endif

    /*
        Get a Proxy instance for this route. First time, this will allocate a new Proxy instance. Second and
        subsequent times, will reuse the existing instance.
     */
    proxy = getProxy(stream->rx->route);
    req = allocProxyRequest(proxy, stream);
    q->queueData = q->pair->queueData = req;

    /*
        Receive a body fully before acquiring a backend when it is of undeclared length or within LimitRequestForm, so
        a trickling client does not hold a backend slot. Larger bodies must declare a length and are streamed.
        An upgrade request carries no body to hold.
     */
    rx = stream->rx;
    if (!rx->eof && !rx->upgrade && (rx->length < 0 ||
            (stream->limits->rxFormSize != HTTP_UNLIMITED && rx->length <= stream->limits->rxFormSize))) {
        req->hold = 1;
        return 0;
    }
    return connectProxyRequest(req);
}

/*
    Client and backend networks share a dispatcher so their events can access request state without locking.
 */
static int connectProxyRequest(ProxyRequest *req)
{
    HttpNet    *net;
    HttpStream *stream;
    Proxy      *proxy;
    ProxyApp   *app;
    bool       failed, retry;
    int        close;

    proxy = req->proxy;
    stream = req->stream;

    lock(proxy);
    if (req->state == PROXY_REQ_CLOSED || stream->error) {
        if (req->state == PROXY_REQ_WAKING) {
            wakeProxyWaiter(proxy);
        }
        if (req->state != PROXY_REQ_CLOSED) {
            req->state = PROXY_REQ_FAILED;
        }
        unlock(proxy);
        return MPR_ERR_CANT_OPEN;
    }
    if (!req->app) {
        failed = 0;
        if ((app = acquireProxyApp(proxy, stream, &failed)) == 0) {
            if (!failed && parkProxyRequest(req)) {
                unlock(proxy);
                return 0;
            }
            req->state = PROXY_REQ_FAILED;
            unlock(proxy);
            if (failed) {
                httpError(stream, HTTP_CODE_SERVICE_UNAVAILABLE, "Cannot allocate ProxyApp for route %s",
                          stream->rx->route->pattern);
            } else {
                httpError(stream, HTTP_CODE_SERVICE_UNAVAILABLE, "Too many requests waiting for a proxy app");
            }
            return MPR_ERR_CANT_OPEN;
        }
        req->app = app;
        req->state = PROXY_REQ_CONNECTING;
        req->backoff = 1;
        req->connectDeadline = mprGetTicks() + PROXY_CONNECT_TIMEOUT;
        mprRemoveEvent(req->timer);
        req->timer = 0;
    }
    app = req->app;
    unlock(proxy);

    net = getProxyNetwork(app, stream->dispatcher, &retry);

    if (!net && retry && mprGetTicks() < req->connectDeadline) {
        // A launched backend is still starting: retry from a timer rather than sleeping on this worker
        lock(proxy);
        req->deferred = 1;
        req->event = mprCreateEvent(stream->dispatcher, "proxy-connect", req->backoff, proxyConnectRetry, req, 0);
        req->backoff = min(req->backoff * 2, 2000);
        unlock(proxy);
        return 0;
    }
    // A deferred request has unread input that nothing else will consume, so close the connection
    close = req->deferred ? HTTP_CLOSE : 0;
    if (!net) {
        httpError(stream, close | HTTP_CODE_SERVICE_UNAVAILABLE, "Cannot allocate network for proxy %s",
                  stream->rx->route->pattern);
    } else {
        net->trace = proxy->trace;
        req->proxyNet = net;
        if ((req->proxyStream = proxyCreateStream(req)) == 0) {
            httpError(stream, close | HTTP_CODE_SERVICE_UNAVAILABLE, "Cannot allocate proxy request for proxy %s",
                      stream->rx->route->pattern);
            httpDestroyNet(net);
            req->proxyNet = 0;
            net = 0;
        }
    }
    if (!net) {
        req->state = PROXY_REQ_FAILED;
        req->app = 0;
        releaseProxyApp(proxy, app);
        return MPR_ERR_CANT_OPEN;
    }
    lock(proxy);
    mprAddItem(app->requests, req);
    req->state = PROXY_REQ_ACTIVE;
    unlock(proxy);
    startProxyRequest(req);
    return 0;
}


// The backend is connected: send the request headers and the body that arrived while the request waited.
static void startProxyRequest(ProxyRequest *req)
{
    HttpPacket *packet;
    HttpStream *stream;
    MprList    *early;
    int        next;

    stream = req->stream;
    transferClientHeaders(stream, req->proxyStream);
    httpSetStreamNotifier(stream, proxyFrontNotifier);
    httpEnableNetEvents(req->proxyNet);
    if (req->upgrade == PROXY_UPGRADE_PENDING) {
        // A deferred upgrade can reach the handler before the backend notifier is installed
        req->proxyStream->upgraded = 1;
        httpPutPacket(req->proxyStream->writeq, httpCreateDataPacket(0));
        httpServiceNetQueues(req->proxyNet, 0);
        httpEnableNetEvents(req->proxyNet);
    }
    if ((early = req->early) != 0) {
        req->early = 0;
        if (req->earlySuspended) {
            req->earlySuspended = 0;
            httpResumeQueue(req->readq, 0);
        }
        for (ITERATE_ITEMS(early, packet, next)) {
            //  The end of the request headers is not the end of an upgraded tunnel
            if (req->upgrade == PROXY_UPGRADE_PENDING && (packet->flags & HTTP_PACKET_END)) {
                continue;
            }
            proxyClientIncoming(req->readq, packet);
        }
        //  The replayed body queued output for the backend
        httpServiceNetQueues(req->proxyNet, 0);
        httpEnableNetEvents(req->proxyNet);
    }
}


// Caller holds lock(proxy). A woken request that loses its slot returns to the front with its original deadline.
static bool parkProxyRequest(ProxyRequest *req)
{
    Proxy *proxy;

    proxy = req->proxy;
    req->deferred = 1;
    if (req->state == PROXY_REQ_WAKING) {
        mprInsertItemAtPos(proxy->waiters, 0, req);
    } else {
        if (mprGetListLength(proxy->waiters) >= PROXY_MAX_WAITERS) {
            return 0;
        }
        mprAddItem(proxy->waiters, req);
        req->timer = mprCreateEvent(req->stream->dispatcher, "proxy-wait", proxy->waitTimeout, proxyWaitTimeout, req,
                                    0);
    }
    req->state = PROXY_REQ_WAITING;
    return 1;
}


// Caller holds lock(proxy). Wake the oldest waiter on its own dispatcher so a launch uses its request data.
static void wakeProxyWaiter(Proxy *proxy)
{
    ProxyRequest *req;

    if ((req = mprGetFirstItem(proxy->waiters)) != 0) {
        mprRemoveItemAtPos(proxy->waiters, 0);
        req->state = PROXY_REQ_WAKING;
        req->event = mprCreateEvent(req->stream->dispatcher, "proxy-wake", 0, proxyWakeRequest, req, 0);
    }
}


static void proxyWakeRequest(ProxyRequest *req, MprEvent *event)
{
    Proxy *proxy;

    proxy = req->proxy;
    lock(proxy);
    if (req->state != PROXY_REQ_WAKING) {
        unlock(proxy);
        return;
    }
    req->event = 0;
    unlock(proxy);
    connectProxyRequest(req);
    httpServiceNetQueues(req->stream->net, 0);
}


static void proxyConnectRetry(ProxyRequest *req, MprEvent *event)
{
    Proxy *proxy;

    proxy = req->proxy;
    lock(proxy);
    if (req->state != PROXY_REQ_CONNECTING) {
        unlock(proxy);
        return;
    }
    req->event = 0;
    unlock(proxy);
    connectProxyRequest(req);
    httpServiceNetQueues(req->stream->net, 0);
}


static void proxyWaitTimeout(ProxyRequest *req, MprEvent *event)
{
    HttpStream *stream;
    Proxy      *proxy;

    proxy = req->proxy;
    stream = req->stream;
    lock(proxy);
    if (req->state != PROXY_REQ_WAITING && req->state != PROXY_REQ_WAKING) {
        unlock(proxy);
        return;
    }
    mprRemoveItem(proxy->waiters, req);
    mprRemoveEvent(req->event);
    if (req->state == PROXY_REQ_WAKING) {
        wakeProxyWaiter(proxy);
    }
    req->event = 0;
    req->timer = 0;
    req->state = PROXY_REQ_FAILED;
    unlock(proxy);
    mprLog("proxy", 0, "Cannot acquire available proxy for %s, running %d", stream->rx->route->pattern,
           mprGetListLength(proxy->apps));
    httpError(stream, HTTP_CLOSE | HTTP_CODE_SERVICE_UNAVAILABLE, "Timed out waiting for a proxy app for route %s",
              stream->rx->route->pattern);
    httpServiceNetQueues(stream->net, 0);
}

/*
    Release a proxy app and request when the request completes. This closes the connection to the Proxy app.
 */
static void proxyCloseRequest(HttpQueue *q)
{
    ProxyRequest *req;

    req = q->queueData;
    lock(req->proxy);
    if (req->state == PROXY_REQ_WAITING) {
        mprRemoveItem(req->proxy->waiters, req);
    } else if (req->state == PROXY_REQ_WAKING) {
        wakeProxyWaiter(req->proxy);
    }
    req->state = PROXY_REQ_CLOSED;
    mprRemoveEvent(req->timer);
    mprRemoveEvent(req->event);
    req->timer = req->event = 0;
    unlock(req->proxy);
    if (req->app) {
        mprRemoveItem(req->app->requests, req);
        releaseProxyApp(req->proxy, req->app);
    }
}

/*
    Release the app even after a failed open. Retire failed, exhausted or exited apps; otherwise return them to the
    idle list.
 */
static void releaseProxyApp(Proxy *proxy, ProxyApp *app)
{
    cchar *msg;

    lock(proxy);
    if (--app->inUse <= 0) {
        msg = "Release Proxy app";
        if (mprRemoveItem(proxy->apps, app) < 0) {
            httpLog(proxy->trace, "proxy", "error", "msg:Cannot find proxy app in list");
        }
        if (app->pid) {
            if (proxy->maxRequests < MAXINT64 && app->nextID >= proxy->maxRequests) {
                app->destroy = 1;
            }
            if (app->destroy) {
                msg = "Kill Proxy app";
                killProxyApp(app);
            }
        }
        if (app->destroy || app->destroyed) {
            closeAppNetworks(app);
        } else {
            app->lastActive = mprGetTicks();
            mprAddItem(proxy->idleApps, app);
        }
        httpLog(proxy->trace, "proxy", "context",
                "msg:%s, pid:%d, idle:%d, active:%d, id:%lld, maxRequests:%lld, destroy:%d, nextId:%lld",
                msg, app->pid, mprGetListLength(proxy->idleApps), mprGetListLength(proxy->apps),
                app->nextID, proxy->maxRequests, app->destroy, app->nextID);
    }
    wakeProxyWaiter(proxy);
    unlock(proxy);
}


static void proxyStartRequest(HttpQueue *q)
{
    ProxyRequest *req;
    HttpStream   *stream;
    HttpRx       *rx;

    req = q->queueData;
    stream = q->stream;
    rx = stream->rx;
    if (scaselessmatch(rx->upgrade, "websocket")) {
        stream->keepAliveCount = 0;
        stream->upgraded = 1;
        rx->eof = 0;
        rx->remainingContent = HTTP_UNLIMITED;
        //  Client bytes after the request headers belong to the tunnel only once the backend answers 101
        req->upgrade = PROXY_UPGRADE_PENDING;
        req->held = mprCreateList(0, 0);
        if (req->proxyStream) {
            req->proxyStream->upgraded = 1;
        }
    }
}

static Proxy *allocProxy(HttpRoute *route)
{
    Proxy *proxy;

    proxy = mprAllocObj(Proxy, manageProxy);
    proxy->magic = PROXY_MAGIC;
    proxy->name = sclone(route->pattern);
    proxy->apps = mprCreateList(0, 0);
    proxy->idleApps = mprCreateList(0, 0);
    proxy->stopping = mprCreateList(0, 0);
    proxy->mutex = mprCreateLock();
    proxy->waiters = mprCreateList(0, 0);
    proxy->waitTimeout = PROXY_WAIT_TIMEOUT;
    proxy->multiplex = PROXY_MAX_MULTIPLEX;
    proxy->maxRequests = PROXY_MAX_REQUESTS;
    proxy->minApps = PROXY_MIN_PROXIES;
    proxy->maxApps = PROXY_MAX_PROXIES;
    proxy->ip = sclone("127.0.0.1");
    proxy->port = 0;
    proxy->protocol = 1;
    proxy->proxyTimeout = PROXY_PROXY_TIMEOUT;
    proxy->ssl = NULL;
    proxy->limits = route->limits;
    proxy->trace = httpCreateTrace(route->trace);
    mprAddItem(proxies, proxy);
    proxy->timer = mprCreateTimerEvent(NULL, "proxy-watchdog", PROXY_WATCHDOG_TIMEOUT,
                                       proxyMaintenance, proxy, MPR_EVENT_QUICK);
    return proxy;
}


static void manageProxy(Proxy *proxy, int flags)
{
    if (flags & MPR_MANAGE_MARK) {
        mprMark(proxy->apps);
        mprMark(proxy->waiters);
        mprMark(proxy->endpoint);
        mprMark(proxy->idleApps);
        mprMark(proxy->ip);
        mprMark(proxy->launch);
        mprMark(proxy->limits);
        mprMark(proxy->name);
        mprMark(proxy->mutex);
        mprMark(proxy->ssl);
        mprMark(proxy->stopping);
        mprMark(proxy->timer);
        mprMark(proxy->trace);
    }
}


static void proxyMaintenance(Proxy *proxy)
{
    ProxyApp *app;
    MprTicks now;
    int      count, next;

    now = mprGetTicks();

    lock(proxy);
    count = mprGetListLength(proxy->apps) + mprGetListLength(proxy->idleApps);
    for (ITERATE_ITEMS(proxy->idleApps, app, next)) {
        if (app->pid && ((now - app->lastActive) > proxy->proxyTimeout)) {
            if (count-- > proxy->minApps) {
                killProxyApp(app);
            }
        }
    }
    unlock(proxy);
}


/*
    Get the proxy structure for a route and save in "extended". Allocate if required.
    One Proxy instance is shared by all using the route.
 */
static Proxy *getProxy(HttpRoute *route)
{
    Proxy *proxy;

    if ((proxy = route->extended) == 0) {
        mprGlobalLock();
        if ((proxy = route->extended) == 0) {
            proxy = route->extended = allocProxy(route);
            proxy->trace = route->trace;
        }
        mprGlobalUnlock();
    }
    return proxy;
}


/*
    Notifier for events relating to the client (browser)
    Confusingly this is the server side of the client connection.
 */
static void proxyFrontNotifier(HttpStream *stream, int event, int arg)
{
    ProxyRequest *req;
    HttpStream   *proxyStream;

    assert(stream->net->endpoint);

    if ((req = stream->writeq->queueData) == 0) {
        return;
    }
    proxyStream = req->proxyStream;
    if (proxyStream == NULL || proxyStream->destroyed) {
        return;
    }
    switch (event) {
    case HTTP_EVENT_READABLE:
    case HTTP_EVENT_WRITABLE:
        break;

    case HTTP_EVENT_ERROR:
        if (!stream->tx->finalizedInput || proxyStream->tx->finalizedOutput) {
            if (stream->upgraded) {
                httpError(proxyStream, HTTP_CLOSE, "Client closed connection");
            } else {
                httpError(proxyStream, HTTP_CLOSE, "Client closed connection before request sent to proxy");
            }
            //  The stream and its dispatcher will be destroyed so switch to the MPR dispatcher
            proxyStream->net->dispatcher = 0;
        }
        break;

    case HTTP_EVENT_DESTROY:
        break;

    case HTTP_EVENT_DONE:
        break;

    case HTTP_EVENT_STATE:
        switch (stream->state) {
        case HTTP_STATE_BEGIN:
        case HTTP_STATE_CONNECTED:
        case HTTP_STATE_FIRST:
        case HTTP_STATE_PARSED:
            break;

        case HTTP_STATE_CONTENT:
            if (stream->rx->upgrade) {
                //  Cause the headers to be pushed out
                httpPutPacket(proxyStream->writeq, httpCreateDataPacket(0));
            }
            break;

        case HTTP_STATE_READY:
            if (!stream->rx->upgrade) {
                httpFinalizeOutput(proxyStream);
            }
            break;

        case HTTP_STATE_RUNNING:
            break;
        case HTTP_STATE_FINALIZED:
            break;
        case HTTP_STATE_COMPLETE:
            break;
        }
        break;
    }
}


/*
    Events for communications with the proxy app
    This is using a client side HTTP to communicate with the proxy
 */
static void proxyBackNotifier(HttpStream *proxyStream, int event, int arg)
{
    ProxyRequest *req;
    HttpNet      *net;
    bool         retiring;

    net = proxyStream->net;
    assert(net->endpoint == 0);

    if ((req = proxyStream->writeq->queueData) == 0) {
        return;
    }
    switch (event) {
    case HTTP_EVENT_READABLE:
    case HTTP_EVENT_WRITABLE:
        break;

    case HTTP_EVENT_DESTROY:
        break;

    case HTTP_EVENT_DONE:
        httpLogStream(proxyStream, "tx.proxy", "result", "msg:Request complete");
        // A network being destroyed must never be pooled: nothing would take it out of parking again.
        retiring = net->destroyed || mprLookupItem(net->streams, proxyStream) < 0;
        if (proxyStream->error) {
            proxyAbortRequest(req);
        }
        httpDestroyStream(proxyStream);
        req->proxyStream = 0;

        if (retiring) {
            break;
        }
        if (net->error || net->eof || proxyStream->error || proxyStream->upgraded ||
            (net->protocol < 2 && proxyStream->keepAliveCount <= 0)) {
            httpDestroyNet(net);
        } else {
            // Another request may take a pooled network at once, so pool it only when this IO event is done with it
            lock(req->proxy);
            mprAddItem(req->app->parking, net);
            unlock(req->proxy);
        }
        break;

    case HTTP_EVENT_ERROR:
        // Send an error when the backend response is rejected.
        proxyAbortRequest(req);
        break;

    case HTTP_EVENT_STATE:
        switch (proxyStream->state) {
        case HTTP_STATE_BEGIN:
        case HTTP_STATE_CONNECTED:
        case HTTP_STATE_FIRST:
            break;
        case HTTP_STATE_PARSED:
            transferProxyHeaders(proxyStream, req->stream);
            break;
        case HTTP_STATE_CONTENT:
        case HTTP_STATE_READY:
        case HTTP_STATE_RUNNING:
        case HTTP_STATE_FINALIZED:
            break;
        case HTTP_STATE_COMPLETE:
            break;
        }
        break;
    }
}


static void proxyNetCallback(HttpNet *net, int event)
{
    ProxyApp *app;

    app = net->data;
    if (!app) {
        return;
    }
    switch (event) {
    case HTTP_NET_DESTROY:
        //  A network being destroyed leaves the pool, whatever path destroys it
        lock(app->proxy);
        mprRemoveItem(app->networks, net);
        mprRemoveItem(app->parking, net);
        unlock(app->proxy);
        break;

    case HTTP_NET_ERROR:
    case HTTP_NET_EOF:
        // Deliver EOF to an active stream so it can complete a close-delimited response or report truncation
        lock(app->proxy);
        if (mprGetListLength(net->streams) == 0) {
            mprRemoveItem(app->networks, net);
            mprRemoveItem(app->parking, net);
            httpDestroyNet(net);
        }
        unlock(app->proxy);
        break;

    case HTTP_NET_IO:
        proxyIO(net, event);
        break;
    }
}


/*
    When we get an IO event on a network, service the associated other network on the same proxy request.
    Backend networks of completed requests are pooled here, once nothing on this dispatcher still uses them.
 */
static void proxyIO(HttpNet *net, int event)
{
    MprDispatcher *dispatcher;
    ProxyApp      *app;
    HttpNet       *n;
    int           more, next;

    dispatcher = net->dispatcher;
    do {
        more = 0;
        for (ITERATE_ITEMS(HTTP->networks, n, next)) {
            if (n->dispatcher && n->dispatcher == dispatcher && n->serviceq->scheduleNext != n->serviceq &&
                !n->destroyed) {
                httpServiceNet(n);
                more = 1;
            }
        }
    } while (more);

    for (ITERATE_ITEMS(HTTP->networks, n, next)) {
        if (n->dispatcher == dispatcher && n->callback == proxyNetCallback && (app = n->data) != 0) {
            lock(app->proxy);
            if (mprRemoveItem(app->parking, n) >= 0) {
                if (app->destroy || app->destroyed) {
                    httpDestroyNet(n);
                } else {
                    parkProxyNetwork(app, n);
                }
                //  A destroyed network leaves HTTP->networks
                if (mprGetItem(HTTP->networks, next - 1) != n) {
                    next--;
                }
            }
            unlock(app->proxy);
        }
    }
}


/*
    Incoming data from the client destined for proxy
 */
static void proxyClientIncoming(HttpQueue *q, HttpPacket *packet)
{
    HttpStream   *stream;
    HttpStream   *proxyStream;
    ProxyRequest *req;

    assert(q);
    assert(packet);
    stream = q->stream;

    if ((req = q->queueData) == 0) {
        return;
    }
    if (req->state != PROXY_REQ_ACTIVE) {
        // startProxyRequest forwards queued packets once the backend connects
        if (req->state == PROXY_REQ_FAILED || req->state == PROXY_REQ_CLOSED) {
            return;
        }
        if (!req->early) {
            req->early = mprCreateList(0, 0);
        }
        req->readq = q;
        req->earlyBytes += httpGetPacketLength(packet);
        mprAddItem(req->early, packet);
        if (req->hold) {
            /*
                A held body is kept in memory without flow control, so it is bounded. The backend is acquired once the
                body has arrived; startProxyRequest then replays the held packets.
             */
            if (stream->limits->rxFormSize != HTTP_UNLIMITED && req->earlyBytes > stream->limits->rxFormSize) {
                if (!stream->error) {
                    httpLimitError(stream, HTTP_CLOSE | HTTP_CODE_LENGTH_REQUIRED,
                        "Body of undeclared length exceeds %lld bytes. Send a Content-Length",
                        (int64) stream->limits->rxFormSize);
                }
                req->early = 0;
                return;
            }
            if (packet->flags & HTTP_PACKET_END) {
                req->hold = 0;
                if (stream->error || connectProxyRequest(req) < 0) {
                    // The held body has no backend to go to: release it and let the error response complete
                    req->early = 0;
                    httpFinalizeInput(stream);
                }
            }
            return;
        }
        if (req->earlyBytes >= PROXY_Q_SIZE && !req->earlySuspended) {
            req->earlySuspended = 1;
            httpSuspendQueue(q);
        }
        return;
    }
    if ((proxyStream = req->proxyStream) == 0) {
        //  The backend finished first: discard the rest of the body. An upgraded tunnel ends with its backend.
        if (packet->flags & HTTP_PACKET_END) {
            httpFinalizeInput(stream);
        } else if (stream->upgraded) {
            httpError(stream, HTTP_ABORT | HTTP_CODE_COMMS_ERROR, "Proxy tunnel closed by the backend");
        }
        return;
    }
    packet->stream = proxyStream;

    if (packet->flags & HTTP_PACKET_END) {
        httpFinalizeInput(stream);
        //  HTTP/2 bodies have no declared length to fall short of
        if (stream->net->protocol < 2 && stream->rx->remainingContent > 0) {
            httpError(stream, HTTP_CODE_BAD_REQUEST, "Client supplied insufficient body data");
        } else {
            httpFinalizeOutput(proxyStream);
        }
    } else if (req->upgrade == PROXY_UPGRADE_REFUSED) {
        return;

    } else if (req->upgrade == PROXY_UPGRADE_PENDING) {
        mprAddItem(req->held, packet);
        httpSuspendQueue(q);

    } else {
        httpPutPacket(proxyStream->writeq, packet);
        /*
            Body packets bypass the read queue, so the generic room test never throttles. Suspend the read queue while
            the proxy is behind; proxyStreamOutgoing resumes it as the proxy drains.
         */
        if (proxyStream->writeq->count >= proxyStream->writeq->max) {
            httpSuspendQueue(q);
        }
    }
}


/*
    Send data back to the client (browser)
 */
static void proxyClientOutgoingService(HttpQueue *q)
{
    HttpPacket   *packet;
    HttpStream   *proxyStream;
    ProxyRequest *req;

    req = q->queueData;
    for (packet = httpGetPacket(q); packet; packet = httpGetPacket(q)) {
        if (!httpWillNextQueueAcceptPacket(q, packet)) {
            httpPutBackPacket(q, packet);
            return;
        }
        httpPutPacketToNext(q, packet);
    }
    /*
        Manual flow control to the proxy stream. Back enable the proxy stream to resume transferring data to this queue
     */
    if ((proxyStream = req->proxyStream) == 0) {
        return;
    }
    assert(!proxyStream->destroyed);
    if (httpIsQueueSuspended(proxyStream->readq)) {
        httpResumeQueue(proxyStream->readq, HTTP_SCHEDULE_QUEUE);
    }
}


/*
    Read a response from the proxy and pass back to the client
    The queue is the proxyStream readq (QueueHead-rx)
 */
static void proxyStreamIncoming(HttpQueue *q)
{
    HttpPacket   *packet;
    HttpStream   *stream;
    ProxyRequest *req;

    req = q->queueData;
    if (req == 0) {
        return;
    }
    //  Client stream
    stream = req->stream;

    //  If client write queue (browser) is suspended, cannot transfer any packets here
    if (httpIsQueueSuspended(stream->writeq)) {
        httpSuspendQueue(q);
        return;
    }

    for (packet = httpGetPacket(q); packet; packet = httpGetPacket(q)) {
        packet->stream = stream;
        /*
            Handle case of bad proxy sending output that is unexpected
         */
        if (stream->tx->finalizedOutput || stream->state < HTTP_STATE_PARSED || stream->state >= HTTP_STATE_FINALIZED) {
            continue;
        }
        //  Test if the client stream will accept this packet, if not, suspend (q)
        if (!httpWillQueueAcceptPacket(q, stream->writeq, packet)) {
            httpPutBackPacket(q, packet);
            return;
        }
        if (packet->flags & HTTP_PACKET_END) {
            httpFinalizeOutput(stream);
        } else {
            httpPutPacket(stream->writeq, packet);
        }
    }
}


// Send the request body on to the proxy and pass back-pressure to the client
static void proxyStreamOutgoing(HttpQueue *q)
{
    HttpPacket   *packet;
    HttpStream   *stream;
    ProxyRequest *req;

    if ((req = q->queueData) == 0) {
        return;
    }
    for (packet = httpGetPacket(q); packet; packet = httpGetPacket(q)) {
        if (!httpWillNextQueueAcceptPacket(q, packet)) {
            httpPutBackPacket(q, packet);
            return;
        }
        httpPutPacketToNext(q, packet);
    }
    // Resume reading the request body now the proxy has drained
    if ((stream = req->stream) != 0 && httpIsQueueSuspended(stream->readq)) {
        httpResumeQueue(stream->readq, 0);
    }
}


/*
    Transfer response headers from the proxy to the client
 */
static void transferProxyHeaders(HttpStream *proxyStream, HttpStream *stream)
{
    Proxy   *proxy;
    MprKey  *kp;
    HttpUri *target, *proxyApp, *uri;
    bool    local;
    cchar   *connection, *location;
    int     complete;

    assert(stream);
    assert(proxyStream);

    httpLogStream(proxyStream, "rx.proxy", "result", "msg:Received headers from proxy");

    // Completing a stream advances it through PARSED even if the backend never sends a status line
    if (proxyStream->error || proxyStream->rx->status < HTTP_CODE_CONTINUE) {
        httpError(stream, HTTP_CLOSE | HTTP_CODE_BAD_GATEWAY, "Backend closed the connection before responding");
        return;
    }
    // A switched backend connection must never return to the pool
    if (proxyStream->rx->status == HTTP_CODE_SWITCHING && !proxyStream->upgraded) {
        httpError(proxyStream, HTTP_CLOSE | HTTP_CODE_BAD_GATEWAY, "Backend switched protocols without an upgrade");
        return;
    }
    /*
        Hop-by-hop fields, and fields the backend names in Connection, describe the backend connection, not the
        response. Upgrade is kept for a 101, and Connection: Close.
     */
    connection = mprLookupKey(proxyStream->rx->headers, "Connection");
    for (ITERATE_KEYS(proxyStream->rx->headers, kp)) {
        if ((httpIsHopByHopHeader(kp->key) &&
             !(scaselessmatch(kp->key, "Upgrade") && proxyStream->rx->status == HTTP_CODE_SWITCHING)) ||
            isConnectionListed(connection, kp->key)) {
            continue;
        }
        httpSetHeaderString(stream, kp->key, kp->data);
    }
    if (connection && scaselesscontains(connection, "Close")) {
        httpSetHeaderString(stream, "Connection", "Close");
    }
    httpRemoveHeader(stream, "Content-Length");
    httpSetHeaderString(stream, "X-Proxied", "true");

    /*
        Handle redirects for internal or external resources. For internal resources,
        modify the location to use the Canonical domain or if not defined, the Host header
        from the initial request. Handle 127.0.0.1 and localhost equality intelligently.
     */
    if ((location = httpGetTxHeader(stream, "Location")) != 0) {
        proxy = getProxy(stream->rx->route);
        proxyApp = httpCreateUri(proxy->endpoint, 0);

        /*
            Host and port will be NULL for relative locations
         */
        target = httpCreateUri(location, 0);

        /*
            The redirection is local if the location is relative (no host), or the "host" matches
            the proxy, is set to "localhost" or "12.7.0.0.1".
            If the redirection is for a local resource use the ext, ref and query, but
            prefix the path with the route prefix. Use the current request IP or Canonical domain
            for the scheme, host and port.
         */
        local = (smatch(target->host, proxyApp->host) ||
                 (((!target->host || smatch(target->host, "localhost") || smatch(target->host, "127.0.0.1")) &&
                   (!proxyApp->host || smatch(proxyApp->host, "localhost") || smatch(proxyApp->host, "127.0.0.1")))));

        if (local && (!target->port || target->port == proxyApp->port)) {
            /*
                Redirection for a local resource (matching hostname and port)
                Get the scheme/host/port for the canonical domain if defined, otherwise the current request endpoint.
             */
            if (stream->rx->route->canonical) {
                uri = httpCloneUri(stream->rx->route->canonical, 0);
                complete = HTTP_COMPLETE_URI;
            } else {
                /*
                    No CanonicalName. Emit a relative reference: the host in rx->parsedUri is the client's own Host
                    header, so the client would choose the redirect domain.
                 */
                uri = httpCloneUri(target, 0);
                uri->scheme = 0;
                uri->host = 0;
                uri->port = 0;
                complete = 0;
            }
            uri->path = sjoin(stream->rx->route->prefix, target->path, NULL);
            uri->ext = target->ext;
            uri->reference = target->reference;
            uri->query = target->query;
        } else {
            //  External redirection - keep as is
            uri = target;
            complete = HTTP_COMPLETE_URI;
        }
        location = httpUriToString(uri, complete);
        httpSetHeaderString(stream, "Location", location);
    }
    httpSetStatus(stream, proxyStream->rx->status);
    resolveUpgrade(proxyStream->writeq->queueData, proxyStream->rx->status == HTTP_CODE_SWITCHING);

    if (proxyStream->rx->status == HTTP_CODE_SWITCHING) {
        proxyStream->rx->remainingContent = HTTP_UNLIMITED;
        stream->keepAliveCount = 0;
        stream->upgraded = 1;
        httpSetHeaderString(stream, "Connection", "Upgrade");
        //  Force headers to be sent to client
        httpPutPacketToNext(stream->writeq, httpCreateDataPacket(0));
    }
}


/*
    Test if the Connection value names the field as one for the backend hop only. Upgrade is handled by the caller.
 */
static bool isConnectionListed(cchar *connection, cchar *key)
{
    char *field, *tok;

    if (!connection || scaselessmatch(key, "Upgrade")) {
        return 0;
    }
    for (field = stok(sclone(connection), ", \t", &tok); field; field = stok(NULL, ", \t", &tok)) {
        if (scaselessmatch(field, key)) {
            return 1;
        }
    }
    return 0;
}


/* Forward held client bytes only after a 101 response. Otherwise discard them and close after the response. */
static void resolveUpgrade(ProxyRequest *req, bool switched)
{
    HttpPacket *packet;
    HttpStream *stream;
    int        next;

    if (!req || req->upgrade != PROXY_UPGRADE_PENDING) {
        return;
    }
    stream = req->stream;
    if (switched) {
        req->upgrade = PROXY_UPGRADE_SWITCHED;
        for (ITERATE_ITEMS(req->held, packet, next)) {
            httpPutPacket(req->proxyStream->writeq, packet);
        }
    } else {
        req->upgrade = PROXY_UPGRADE_REFUSED;
        stream->upgraded = 0;
        stream->keepAliveCount = 0;
        stream->rx->remainingContent = 0;
        httpFinalizeInput(stream);
        httpFinalizeOutput(req->proxyStream);
    }
    req->held = 0;
    httpResumeQueue(stream->readq, 0);
}


// Fields a backend may trust as set by its proxy. Appweb sets its own copy, so any client copy is dropped.
static cchar *clientForwardingHeaders[] = {
    "Forwarded", "Front-End-Https", "X-Canonical", "X-Forwarded-Host", "X-Forwarded-Port", "X-Forwarded-Prefix",
    "X-Forwarded-Scheme", "X-Forwarded-Server", "X-Forwarded-Ssl", "X-Hostname", "X-Original-URL", "X-Rewrite-URL",
    "X-Url-Scheme", NULL
};

/*
    Transfer request headers from the client to the proxy
 */
static void transferClientHeaders(HttpStream *stream, HttpStream *proxyStream)
{
    MprKey    *kp;
    HttpHost  *host;
    HttpRoute *route;
    cchar     **cp, *hval;
    bool      authenticated;

    assert(stream);
    assert(proxyStream);

    host = stream->host;
    route = stream->rx->route;

    /*
        A credential Appweb has consumed is not passed on. Hop-by-hop fields describe the client connection. Upgrade
        is kept for WebSockets. Underscore names are dropped as they alias hyphenated fields in a backend.
     */
    authenticated = route->auth && route->auth->type;
    for (ITERATE_KEYS(stream->rx->headers, kp)) {
        if ((httpIsHopByHopHeader(kp->key) && !scaselessmatch(kp->key, "Upgrade")) || schr(kp->key, '_') ||
            scaselessmatch(kp->key, "Cookie") || (authenticated && scaselessmatch(kp->key, "Authorization"))) {
            continue;
        }
        httpSetHeaderString(proxyStream, kp->key, kp->data);
    }
    if ((hval = mprLookupKey(stream->rx->headers, "Connection")) != 0 && scaselesscontains(hval, "Upgrade")) {
        httpSetHeaderString(proxyStream, "Connection", "Upgrade");
    }
    // The backend receives the cookies a CGI program would: this server's own session cookie is kept back
    if ((hval = maGetGatewayCookies(stream, mprLookupKey(stream->rx->headers, "Cookie"))) != 0) {
        httpSetHeaderString(proxyStream, "Cookie", hval);
    }
    httpRemoveHeader(proxyStream, "Content-Length");

    // Replace client-supplied forwarding headers. Append the peer to X-Forwarded-For: only the last hop is trusted.
    for (cp = clientForwardingHeaders; *cp; cp++) {
        httpRemoveHeader(proxyStream, *cp);
    }
    if ((hval = httpGetTxHeader(proxyStream, "X-Forwarded-For")) != 0) {
        httpSetHeader(proxyStream, "X-Forwarded-For", "%s, %s", hval, stream->net->ip);
    } else {
        httpSetHeaderString(proxyStream, "X-Forwarded-For", stream->net->ip);
    }
    httpSetHeaderString(proxyStream, "X-Forwarded-Proto", stream->secure ? "https" : "http");
    httpSetHeaderString(proxyStream, "X-Real-IP", stream->net->ip);
    httpSetHeaderString(proxyStream, "X-Client", stream->net->ip);
    httpSetHeaderString(stream, "X-Proxied", "true");

    if (stream->rx->route->canonical) {
        httpSetHeaderString(proxyStream, "X-Canonical",
                            httpUriToString(stream->rx->route->canonical, HTTP_COMPLETE_URI));
    } else if (host->hostname) {
        httpSetHeaderString(proxyStream, "X-Hostname", host->hostname);
    }
}

/************************************************ ProxyApp
 ***************************************************************/
/*
    The ProxyApp represents the connection to a single Proxy app instance
 */
static ProxyApp *allocProxyApp(Proxy *proxy)
{
    ProxyApp   *app;
    static int nextSeqno = 0;

    app = mprAllocObj(ProxyApp, manageProxyApp);
    app->proxy = proxy;
    app->trace = proxy->trace;
    app->requests = mprCreateList(0, 0);
    app->networks = mprCreateList(0, 0);
    app->parking = mprCreateList(0, 0);
    app->nextID = 1;
    app->seqno = nextSeqno++;
    return app;
}


//  Should be called with proxy locked
static void closeAppNetworks(ProxyApp *app)
{
    HttpNet *net;
    int     next;

    for (ITERATE_ITEMS(app->networks, net, next)) {
        httpDestroyNet(net);
    }
}


/*
    Pool an idle backend network. Called with lock(proxy). An idle handler retires the network if the backend closes
    it. A request re-checks a pooled network before use as the handler may not have run.
 */
static void parkProxyNetwork(ProxyApp *app, HttpNet *net)
{
    if (net->sock) {
        mprRemoveSocketHandler(net->sock);
    }
    // Pending output could reach the next owner of a pooled connection
    if (net->destroyed || !net->sock || (net->sock->flags & (MPR_SOCKET_EOF | MPR_SOCKET_DISCONNECTED)) ||
            net->socketq->count > 0 || net->ioCount > 0 || mprSocketHasBufferedWrite(net->sock)) {
        httpDestroyNet(net);
        return;
    }
    mprAddSocketHandler(net->sock, MPR_READABLE, NULL, proxyIdleIO, net, 0);
    mprPushItem(app->networks, net);
}


// An idle network has nothing to read: readable means the backend closed it
static void proxyIdleIO(HttpNet *net, MprEvent *event)
{
    ProxyApp *app;

    app = net->data;
    lock(app->proxy);
    if (mprRemoveItem(app->networks, net) >= 0) {
        httpDestroyNet(net);
    }
    unlock(app->proxy);
}


//  Test that a pooled network is still open and has no unsolicited bytes from the backend
static bool isIdleNetAlive(HttpNet *net)
{
    char  byte;
    ssize rc;

    if (net->destroyed || !net->sock ||
        net->sock->flags & (MPR_SOCKET_EOF | MPR_SOCKET_DISCONNECTED | MPR_SOCKET_BUFFERED_READ)) {
        return 0;
    }
    rc = recv(net->sock->fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    return rc < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
}


static void manageProxyApp(ProxyApp *app, int flags)
{
    if (flags & MPR_MANAGE_MARK) {
        mprMark(app->networks);
        mprMark(app->parking);
        mprMark(app->proxy);
        mprMark(app->requests);
        mprMark(app->signal);
        mprMark(app->trace);
    }
}


static ProxyApp *acquireProxyApp(Proxy *proxy, HttpStream *stream, bool *failed)
{
    ProxyApp *app, *bestApp;
    int      bestCount, next;

    /*
        Locate a ProxyApp to serve the request. Use an idle app first, else start a new app if under the limits, else
        use the lightest loaded app with spare multiplex capacity. Returns null if none is available or starting
        failed, in which case failed is set.
     */
    for (ITERATE_ITEMS(proxy->idleApps, app, next)) {
        if (app->destroy || app->destroyed) {
            continue;
        }
        mprRemoveItemAtPos(proxy->idleApps, next - 1);
        mprAddItem(proxy->apps, app);
        break;
    }
    if (!app) {
        if (mprGetListLength(proxy->apps) < proxy->maxApps) {
            if ((app = startProxyApp(proxy, stream)) != 0) {
                mprAddItem(proxy->apps, app);
            } else {
                *failed = 1;
            }
        } else {
            // Reserve the app during selection as connection and registration happen after unlocking
            bestApp = 0;
            bestCount = MAXINT;
            for (ITERATE_ITEMS(proxy->apps, app, next)) {
                if (!app->destroy && !app->destroyed && app->inUse < proxy->multiplex && app->inUse < bestCount) {
                    bestApp = app;
                    bestCount = app->inUse;
                }
            }
            app = bestApp;
        }
    }
    if (app) {
        app->lastActive = mprGetTicks();
        app->inUse++;
    }
    return app;
}

static HttpNet *getProxyNetwork(ProxyApp *app, MprDispatcher *dispatcher, bool *retry)
{
    HttpNet *net;
    Proxy   *proxy;
    int     level, protocol;

    proxy = app->proxy;
    *retry = 0;

    lock(proxy);
    while ((net = mprPopItem(app->networks)) != 0) {
        if (net->sock) {
            mprRemoveSocketHandler(net->sock);
        }
        if (!isIdleNetAlive(net)) {
            httpDestroyNet(net);
            continue;
        }
        // Switch to the client dispatcher to serialize the request's events on both networks
        assert(!(dispatcher->flags & MPR_DISPATCHER_DESTROYED));
        net->dispatcher = dispatcher;
        net->sharedDispatcher = 1;
        unlock(proxy);
        return net;
    }
    unlock(proxy);

    protocol = proxy->protocol;
    if (protocol >= 2 && !proxy->ssl) {
        mprLog("proxy error", 0, "Cannot use HTTP/2 when SSL is not configured inside ProxyConfig");
        protocol = 1;
    }

    if ((net = httpCreateNet(dispatcher, NULL, protocol, HTTP_NET_ASYNC)) == 0) {
        return net;
    }
    net->sharedDispatcher = 1;
    net->limits = httpCloneLimits(proxy->limits);
    net->data = app;

    net->trace = app->trace;
    level = PTOI(mprLookupKey(net->trace->events, "packet"));
    net->tracing = (net->trace->level >= level) ? 1 : 0;

    httpSetNetCallback(net, proxyNetCallback);

    mprAddRoot(net);
    if (httpConnectNet(net, proxy->ip, proxy->port, proxy->ssl) == 0) {
        mprLog("proxy", 2, "Proxy connected to %s:%d", proxy->ip, proxy->port);
        mprRemoveRoot(net);
        return net;
    }
    mprRemoveRoot(net);
    httpDestroyNet(net);

    //  Wait only for a launched backend that is starting
    *retry = proxy->launch && !app->destroyed;
    if (!*retry) {
        mprLog("proxy error", 0, "Cannot connect to proxy %s at %s:%d", proxy->name, proxy->ip, proxy->port);
    }
    return 0;
}

/*
    Start a new Proxy app process. Called with lock(proxy)
 */
static ProxyApp *startProxyApp(Proxy *proxy, HttpStream *stream)
{
    ProxyApp *app;
    cchar    **argv, *command;
    int      execErrno;

    app = allocProxyApp(proxy);

    if (proxy->launch) {
        if (mprMakeArgv(proxy->launch, &argv, 0) < 1) {
            mprLog("error proxy", 0, "Empty ProxyConnect launch command for %s", proxy->name);
            return NULL;
        }
        command = argv[0];

        httpLog(app->trace, "proxy", "context", "msg:Start Proxy app, command:%s", command);

        if (!app->signal) {
            app->signal = mprAddSignalHandler(SIGCHLD, proxyDeath, app, NULL, MPR_SIGNAL_BEFORE);
        }
        if ((app->pid = maLaunchProgram(command, argv, (cchar**) environ, -1, PROXY_DEBUG, &execErrno)) < 0) {
            app->pid = 0;
            mprRemoveSignalHandler(app->signal);
            app->signal = 0;
            if (execErrno) {
                mprLog("error proxy", 0, "Cannot execute proxy program \"%s\": %s. Check the ProxyConnect "
                       "launch path exists and is executable.", command, strerror(execErrno));
            } else {
                mprLog("error proxy", 0, "Cannot start proxy program \"%s\"", command);
            }
            return NULL;
        }
        httpLog(app->trace, "proxy", "context", "msg:Proxy started, command:%s, pid:%d", command, app->pid);
    }
    return app;
}


/*
    Proxy process has died, so reap the status and inform relevant streams.
    WARNING: this may be called before all the data has been read from the socket, so we must not set eof = 1 here.
    WARNING: runs on the MPR dispatcher. Everyting must be "proxy" locked.
 */
static void proxyDeath(ProxyApp *app, MprSignal *sp)
{
    HttpNet      *net;
    Proxy        *proxy;
    ProxyRequest *req;
    int          next, status;

    proxy = app->proxy;

    lock(proxy);
    if (app->pid > 0 && waitpid(app->pid, &status, WNOHANG) == app->pid) {
        httpLog(app->trace, "proxy", WEXITSTATUS(status) == 0 ? "context" : "error",
                "msg:Proxy exited, pid:%d, status:%d", app->pid, WEXITSTATUS(status));
        if (app->signal) {
            mprRemoveSignalHandler(app->signal);
            app->signal = 0;
        }
        if (mprLookupItem(app->proxy->idleApps, app) >= 0) {
            mprRemoveItem(app->proxy->idleApps, app);
        }
        mprRemoveItem(app->proxy->stopping, app);
        app->destroyed = 1;
        app->pid = 0;

        /*
            Notify all requests on their relevant dispatcher
         */
        for (ITERATE_ITEMS(app->requests, req, next)) {
            mprCreateLocalEvent(req->stream->dispatcher, "proxy-reap", 0, proxyAbortRequest, req, 0);
        }
        // Pooled networks belong to no request, so retire them here under the lock
        while ((net = mprGetFirstItem(app->networks)) != 0) {
            proxyIdleIO(net, NULL);
        }
    }
    unlock(proxy);
}


/*
    Clean / abort request
 */
static void proxyAbortRequest(ProxyRequest *req)
{
    HttpStream *stream;

    if (mprLookupItem(req->app->requests, req) < 0) {
        // Closed before a reap event ran, so the stream may now serve another request
        return;
    }
    stream = req->stream;
    if (stream->state <= HTTP_STATE_BEGIN || stream->rx->route == NULL) {
        // Request already complete and stream has been recycled (prepared for next request)
        return;
    }
    httpError(stream, HTTP_CLOSE | HTTP_CODE_BAD_GATEWAY, "Proxy comms error");
    // Send now because proxy events do not service the client network.
    httpServiceNet(stream->net);
}


/*
    Kill the Proxy app due to error or maxRequests limit being exceeded. An app that ignores SIGTERM is sent SIGKILL
    after the grace period.
 */
static void killProxyApp(ProxyApp *app)
{
    lock(app->proxy);
    if (app->pid && !app->terminated) {
        httpLog(app->trace, "proxy", "context", "msg:Kill Proxy process, pid:%d", app->pid);
        kill(app->pid, SIGTERM);
        app->destroyed = 1;
        app->terminated = 1;
        mprAddItem(app->proxy->stopping, app);
        mprCreateEvent(NULL, "proxy-kill", PROXY_STOP_GRACE, killStuckProxyApp, app, MPR_EVENT_QUICK);
    }
    unlock(app->proxy);
}


// The app has not been reaped since it was sent SIGTERM
static void killStuckProxyApp(ProxyApp *app, MprEvent *event)
{
    lock(app->proxy);
    if (app->pid > 0) {
        httpLog(app->trace, "proxy", "error", "msg:Proxy process ignored SIGTERM, pid:%d", app->pid);
        kill(app->pid, SIGKILL);
    }
    unlock(app->proxy);
}

/************************************************ ProxyRequest
 ***********************************************************/

static ProxyRequest *allocProxyRequest(Proxy *proxy, HttpStream *stream)
{
    ProxyRequest *req;

    req = mprAllocObj(ProxyRequest, manageProxyRequest);
    req->stream = stream;
    req->trace = proxy->trace;
    req->proxy = proxy;
    return req;
}

static HttpStream *proxyCreateStream(ProxyRequest *req)
{
    HttpStream *proxyStream, *stream;
    HttpRx     *rx;
    Proxy      *proxy;
    cchar      *path;

    stream = req->stream;
    rx = stream->rx;
    proxy = req->proxy;

    if ((proxyStream = httpCreateStream(req->proxyNet, 0)) == 0) {
        return 0;
    }
    httpSetStreamNotifier(proxyStream, proxyBackNotifier);
    httpSetNetCallback(stream->net, proxyIO);
    httpCreatePipeline(proxyStream);
    proxyStream->readq->service = proxyStreamIncoming;
    // Give the proxy write queue a service routine so request body data is counted there, to measure the backlog.
    proxyStream->writeq->service = proxyStreamOutgoing;

    proxyStream->trace = proxy->trace;
    proxyStream->proxied = 1;
    proxyStream->writeq->queueData = proxyStream->readq->queueData = req;
    proxyStream->rx->route = stream->http->clientRoute;

    /*
        Forward the authorized, normalized path. Re-encode URI delimiters, including ? and #.
     */
    path = sreplace(sreplace(mprUriEncode(rx->pathInfo, MPR_ENCODE_URI), "?", "%3F"), "#", "%23");
    proxyStream->tx->parsedUri = httpCreateUri(path, 0);
    proxyStream->tx->parsedUri->query = rx->parsedUri->query;
    proxyStream->tx->method = stream->rx->method;
    proxyStream->limits->inactivityTimeout = proxy->proxyTimeout;

    httpSetState(proxyStream, HTTP_STATE_CONNECTED);
    return proxyStream;
}


static void manageProxyRequest(ProxyRequest *req, int flags)
{
    if (flags & MPR_MANAGE_MARK) {
        mprMark(req->app);
        mprMark(req->held);
        mprMark(req->proxy);
        mprMark(req->proxyNet);
        mprMark(req->proxyStream);
        mprMark(req->stream);
        mprMark(req->trace);
        mprMark(req->timer);
        mprMark(req->event);
        mprMark(req->early);
        mprMark(req->readq);
    }
}


/*
    <ProxyConfig>
    </ProxyConfig>
 */
static int proxyConfigDirective(MaState *state, cchar *key, cchar *value)
{
    if (state->enabled && state->route == state->host->defaultRoute) {
        mprLog("error appweb config", 0, "<ProxyConfig> is valid only inside a <Route>. At line %d in %s",
               state->lineNumber, state->filename);
        return MPR_ERR_BAD_SYNTAX;
    }
    state = maPushState(state);
    state->block = sclone(key + 1);
    /*
        Every SSLxxx directive in this block configures the outbound connection to the backend, not this server's
        listener, so mark the scope.
     */
    state->flags |= MA_PARSE_PROXY_CLIENT;
    if (state->enabled) {
        state->route = httpCreateInheritedRoute(state->route);
        /* The inherited SSL object is the listener's. The block builds its own client object. */
        state->route->ssl = NULL;
    }
    return 0;
}

/*
    </ProxyConfig>
 */
static int proxyCloseConfigDirective(MaState *state, cchar *key, cchar *value)
{
    Proxy *proxy;

    if (maCheckBlockClose(state, key) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    // The Proxy belongs to the route enclosing this block, not to the inherited route the block created
    proxy = getProxy(state->prev->route);
    if (state->route != state->prev->route) {
        /*
            Extract SSL and limit configuration. The block's SSL object wins over ProxyConnect defaults, so re-apply
            the ALPN it asked for.
         */
        if (state->route->ssl) {
            proxy->ssl = state->route->ssl;
            if (proxy->protocol == 2) {
                mprSetSslAlpn(proxy->ssl, "h2");
            }
        }
        proxy->limits = state->route->limits;
    }
    maPopState(state);
    return 0;
}


static int proxyConnectDirective(MaState *state, cchar *key, cchar *value)
{
    Proxy *proxy;
    cchar *endpoint, *args;
    char  *option, *ovalue, *tok;

    proxy = getProxy(state->route);

    if (!maTokenize(state, value, "%S ?*", &endpoint, &args)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    proxy->endpoint = endpoint;

    if (args && *args) {
        for (option = maGetNextArg(sclone(args), &tok); option; option = maGetNextArg(tok, &tok)) {
            option = ssplit(option, " =\t,", &ovalue);
            ovalue = strim(ovalue, "\"'", MPR_TRIM_BOTH);

            if (smatch(option, "maxRequests")) {
                proxy->maxRequests = httpGetNumber(ovalue);
                if (proxy->maxRequests < 1) {
                    proxy->maxRequests = 1;
                }

            } else if (smatch(option, "http1")) {
                proxy->protocol = 1;
                proxy->ssl = 0;

            } else if (smatch(option, "http2")) {
#if ME_HTTP_HTTP2
                proxy->protocol = 2;
                if (!proxy->ssl) {
                    proxy->ssl = mprCreateSsl(0);
                }
                mprSetSslAlpn(proxy->ssl, "h2");
#else
                mprLog("proxy error", 0, "ProxyConnect http2: HTTP/2 is not enabled in this build");
                return MPR_ERR_BAD_STATE;
#endif

            } else if (smatch(option, "launch")) {
                proxy->launch = sclone(httpExpandRouteVars(state->route, ovalue));

            } else if (smatch(option, "max")) {
                proxy->maxApps = httpGetInt(ovalue);
                if (proxy->maxApps < 1) {
                    proxy->maxApps = 1;
                }

            } else if (smatch(option, "min")) {
                proxy->minApps = httpGetInt(ovalue);
                if (proxy->minApps < 1) {
                    proxy->minApps = 0;
                }

            } else if (smatch(option, "multiplex")) {
                proxy->multiplex = httpGetInt(ovalue);
                if (proxy->multiplex < 1) {
                    proxy->multiplex = 1;
                }

            } else if (smatch(option, "ssl")) {
                if (!proxy->ssl) {
                    proxy->ssl = mprCreateSsl(0);
                }

            } else if (smatch(option, "timeout")) {
                proxy->proxyTimeout = httpGetTicks(ovalue);
                if (proxy->proxyTimeout < (30 * TPS)) {
                    proxy->proxyTimeout = 30 * TPS;
                }

            } else if (smatch(option, "wait")) {
                proxy->waitTimeout = httpGetTicks(ovalue);
                if (proxy->waitTimeout < TPS) {
                    proxy->waitTimeout = TPS;
                }
            } else {
                mprLog("proxy error", 0, "Unknown Proxy option %s", option);
                return MPR_ERR_BAD_SYNTAX;
            }
        }
    }

    /*
        Pre-test the endpoint
     */
    if (mprParseSocketAddress(proxy->endpoint, &proxy->ip, &proxy->port, NULL, 9128) < 0) {
        mprLog("proxy error", 0, "Cannot bind Proxy proxy address: %s", proxy->endpoint);
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


static int proxyLogDirective(MaState *state, cchar *key, cchar *value)
{
    Proxy *proxy;

    proxy = getProxy(state->route);
    proxy->trace = httpCreateTrace(proxy->trace);
    proxy->trace->flags &= ~MPR_LOG_CMDLINE;
    return maTraceLogDirective(state, proxy->trace, key, value);
}


static int proxyTraceDirective(MaState *state, cchar *key, cchar *value)
{
    Proxy *proxy;

    proxy = getProxy(state->route);
    if (proxy->trace == 0) {
        proxy->trace = httpCreateTrace(proxy->trace);
        proxy->trace->flags &= ~MPR_LOG_CMDLINE;
    }
    proxy->trace->flags &= ~MPR_LOG_CMDLINE;
    return maTraceDirective(state, proxy->trace, key, value);
}



#if ME_DEBUG
static void proxyInfo(void *ignored, MprSignal *sp)
{
    Proxy        *proxy;
    ProxyApp     *app;
    ProxyRequest *req;
    Http         *http;
    HttpHost     *host;
    HttpRoute    *route;
    HttpStream   *stream;
    int          nextHost, nextRoute, nextApp, nextReq;

    http = HTTP;
    print("\nProxy Report:");
    for (ITERATE_ITEMS(http->hosts, host, nextHost)) {
        for (ITERATE_ITEMS(host->routes, route, nextRoute)) {
            if ((proxy = route->extended) == 0 || proxy->magic != PROXY_MAGIC) {
                continue;
            }
            print("\nRoute %-40s ip %s:%d", route->pattern, proxy->ip, proxy->port);
            for (ITERATE_ITEMS(proxy->apps, app, nextApp)) {
                print("\n    App free networks %d, requests %d, seqno %d\n",
                      app->networks->length, app->requests->length, app->seqno);
                for (ITERATE_ITEMS(app->requests, req, nextReq)) {
                    stream = req->stream;
                    print(
                        "        Req %p network %p mask 0x%x, req eof %d, state %d, finalized output %d, input %d, error %d, netMask 0x%x",
                        req, req->proxyNet, req->proxyNet->eventMask, req->proxyNet->eof, stream->state,
                        stream->tx->finalizedOutput, stream->tx->finalizedInput, stream->error,
                        stream->net->eventMask);
                }
            }
        }
    }
}
#endif

#endif /* ME_COM_PROXY */

/*
    Copyright (c) Embedthis Pty Ltd. All Rights Reserved.
    This software is distributed under a commercial license. Consult the LICENSE.md
    distributed with this software for full details and copyrights.
 */
