/*
    proxy-short-body.tst.c - The proxy refuses an HTTP/1 request body that ends short of its Content-Length

    The end of an HTTP/1 request body with bytes still outstanding means the client sent less than it declared. The
    request is refused with 400 rather than forwarded as complete. An HTTP/2 body has no declared length, so its end
    is never short.
 */

#include "testme.h"
#define ME_COM_PROXY 1
/* Match the generated product build: these switches affect the Http structure layout. */
#define ME_HTTP_HTTP2 1
#define ME_HTTP_WEB_SOCKETS 1
#include "appweb.h"

#if ME_UNIX_LIKE
#define httpProxyInit shortBodyTestProxyInit
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-conversion"
#endif
#include "../../src/modules/proxyHandler.c"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

static HttpStream *createStream(HttpNet *net)
{
    HttpStream *stream;

    stream = httpCreateStream(net, 0);
    httpCreateRx(stream);
    httpCreateTx(stream, 0);
    stream->rx->route = httpCreateRoute(0);
    stream->rx->uri = sclone("/short-body");
    stream->state = HTTP_STATE_RUNNING;
    return stream;
}


/*
    Deliver the end of the request body with "remaining" bytes of the declared length outstanding. Returns whether the
    request was refused and its status. Http's list of networks does not retain them, so both are destroyed here.
 */
static bool endBody(int protocol, MprOff remaining, int *status)
{
    HttpNet      *net, *proxyNet;
    HttpStream   *stream;
    HttpQueue    *q;
    HttpPacket   *packet;
    ProxyRequest *req;
    bool         error;

    net = httpCreateNet(0, httpCreateEndpoint("127.0.0.1", 0, 0), protocol, 0);
    net->ip = sclone("127.0.0.1");
    proxyNet = httpCreateNet(0, 0, 1, 0);
    mprAddRoot(net);
    mprAddRoot(proxyNet);

    stream = createStream(net);
    stream->rx->remainingContent = remaining;
    req = mprAllocStruct(ProxyRequest);
    req->stream = stream;
    req->state = PROXY_REQ_ACTIVE;
    req->proxyStream = createStream(proxyNet);

    q = httpCreateQueue(net, stream, HTTP->proxyHandler, HTTP_QUEUE_RX, 0);
    q->queueData = req;
    packet = httpCreateEndPacket();
    proxyClientIncoming(q, packet);

    error = stream->error;
    *status = stream->tx->status;
    httpDestroyNet(proxyNet);
    httpDestroyNet(net);
    mprRemoveRoot(net);
    mprRemoveRoot(proxyNet);
    return error;
}
#endif

int main(int argc, char **argv)
{
#if ME_UNIX_LIKE
    int status;

    mprCreate(argc, argv, 0);
    httpCreate(HTTP_SERVER_SIDE | HTTP_CLIENT_SIDE);
    shortBodyTestProxyInit(HTTP, 0);

    ttrue(endBody(1, 5, &status), "an HTTP/1 body that ends short must be refused");
    teqi(status, HTTP_CODE_BAD_REQUEST, "the short body is answered 400");

    tfalse(endBody(1, 0, &status), "a complete HTTP/1 body is not refused");

    tfalse(endBody(2, HTTP_UNLIMITED, &status), "an HTTP/2 body has no declared length to fall short of");
    mprDestroy();
#else
    tskip("the proxy handler is ME_UNIX_LIKE only");
#endif
    return 0;
}
