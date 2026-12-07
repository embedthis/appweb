/*
    fast-end-status.tst.c - The application status in an END_REQUEST record is decoded as an unsigned value

    The four status bytes are big endian. A first byte of 0x80 or more must not be shifted into the sign bit of an int
    (undefined behavior), and the logged status is the unsigned value the application returned.
 */

#include "testme.h"
#define ME_COM_FAST 1
/* Match the generated product build: these switches affect the Http structure layout. */
#define ME_HTTP_HTTP2 1
#define ME_HTTP_WEB_SOCKETS 1
#include "appweb.h"

#if ME_UNIX_LIKE
#define httpFastInit endStatusTestFastInit
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-conversion"
#endif
#include "../../src/modules/fastHandler.c"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

static char traced[8192];

static void capture(HttpTrace *trace, cchar *data, ssize len)
{
    ssize used;

    used = (ssize) slen(traced);
    if (len > 0 && used + len < (ssize) sizeof(traced)) {
        memcpy(&traced[used], data, (size_t) len);
        traced[used + len] = '\0';
    }
}


static void endRequest(cchar *status, cchar *expected)
{
    HttpNet     *net;
    HttpStream  *stream;
    HttpPacket  *packet;
    FastApp     *app;
    FastRequest *req;
    char        end[8];

    net = httpCreateNet(0, httpCreateEndpoint("127.0.0.1", 0, 0), 1, 0);
    net->ip = sclone("127.0.0.1");
    stream = httpCreateStream(net, 0);
    httpCreateRx(stream);
    httpCreateTx(stream, 0);
    stream->rx->route = httpCreateRoute(0);
    stream->rx->uri = sclone("/end-status");
    stream->state = HTTP_STATE_RUNNING;
    app = allocFastApp(mprAllocStruct(Fast), stream);
    req = allocFastRequest(app->fast, stream);
    req->app = app;
    attachFastRequest(req, 0);

    //  appStatus (4 bytes), protocolStatus, 3 reserved
    memcpy(end, status, 4);
    memset(&end[4], 0, 4);
    packet = httpCreateDataPacket(8);
    mprPutBlockToBuf(packet->content, end, sizeof(end));
    traced[0] = '\0';
    fastHandlerResponse(req, FAST_END_REQUEST, packet);

    ttrue(req->ended, "a complete request ends");
    tcontains(traced, expected, "the application status is logged unsigned");
    httpDestroyNet(net);
}
#endif

int main(int argc, char **argv)
{
#if ME_UNIX_LIKE
    mprCreate(argc, argv, 0);
    httpCreate(HTTP_SERVER_SIDE | HTTP_CLIENT_SIDE);
    endStatusTestFastInit(HTTP, 0);
    httpSetTraceLevel(HTTP->trace, 6);
    httpSetTraceLogger(HTTP->trace, capture);

    endRequest("\xff\xff\xff\xff", "4294967295");
    endRequest("\x80\x00\x00\x01", "2147483649");
    endRequest("\x00\x00\x01\x02", "258");
    mprDestroy();
#else
    tskip("FastCGI is ME_UNIX_LIKE only");
#endif
    return 0;
}
