/*
    gateway-reparse-after-error.tst.c - Gateway output after a refused header block must not reframe the error

    Once maParseCgiResponse() has refused a CGI or FastCGI header block (httpError, 502), later gateway output must
    not change the status, length or headers of the error response the server is sending.

    FastCGI drops the refused record but leaves the headers unparsed, so the next STDOUT record arrives as a fresh
    header block. CGI keeps the refused packet and, while the request body is still arriving, parses it again with the
    next read. A Content-Length in that later output would set the length of the error page, and Status or Location
    would replace the 502. On a keep-alive connection the client reads a 502 declaring a length the page does not
    have, or a 200 followed by the rest of the error page.
 */

/********************************* Includes ***********************************/

#include "testme.h"
#define ME_COM_FAST 1
/* Match the generated product build: these switches affect the Http structure layout. */
#define ME_HTTP_HTTP2 1
#define ME_HTTP_WEB_SOCKETS 1
#include "appweb.h"

/************************************ Code ************************************/

static HttpEndpoint *endpoint;

static HttpStream *makeStream(void)
{
    HttpNet    *net;
    HttpStream *stream;

    //  A server-side network so httpError() produces the error page a client would receive
    net = httpCreateNet(0, endpoint, 1, 0);
    net->ip = sclone("127.0.0.1");
    stream = httpCreateStream(net, 0);
    httpCreateRx(stream);
    httpCreateTx(stream, 0);
    stream->host = httpGetDefaultHost();
    stream->rx->route = httpGetDefaultRoute(0);
    stream->rx->parsedUri = httpCreateUri("/fast/x.php", 0);
    stream->rx->uri = sclone("/fast/x.php");
    stream->rx->pathInfo = sclone("/fast/x.php");
    stream->rx->method = sclone("GET");
    stream->rx->flags |= HTTP_GET;
    mprAddRoot(net);
    return stream;
}

static MprBuf *makeBuf(cchar *text)
{
    MprBuf *buf;

    buf = mprCreateBuf(256, -1);
    mprPutStringToBuf(buf, text);
    return buf;
}

/*
    FastCGI: the refused record is dropped and the next STDOUT record is a new buffer
 */
static void testFastNextRecord(cchar *next)
{
    HttpStream *stream;
    MprOff     declared, errorLength;
    bool       rc;

    stream = makeStream();
    declared = -1;
    rc = maParseCgiResponse(stream, makeBuf("X: y\r\nBad Name: z\r\n\r\n"), "FastCGI", 0, NULL, &declared);
    tfalse(rc, "a header name that is not a token is refused");
    ttrue(stream->error, "the refusal is an error");
    teqi(stream->tx->status, HTTP_CODE_BAD_GATEWAY, "the error response is a 502");
    errorLength = stream->tx->length;
    ttrue(errorLength > 0, "the error page sets the response length");

    maParseCgiResponse(stream, makeBuf(next), "FastCGI", 0, NULL, &declared);
    teqi(stream->tx->status, HTTP_CODE_BAD_GATEWAY, "later gateway output must not change the error status");
    teqz(stream->tx->length, errorLength, "later gateway output must not change the error page length");
    tfalse(httpGetTxHeader(stream, "Location"), "later gateway output must not add a redirect");
    httpDestroyNet(stream->net);
    mprRemoveRoot(stream->net);
}

/*
    CGI: the refused packet is kept and parsed again after the next read appends to it
 */
static void testCgiSameBuffer(void)
{
    HttpStream *stream;
    MprBuf     *buf;
    MprOff     declared, errorLength;
    cchar      *location;

    stream = makeStream();
    declared = -1;
    location = 0;
    buf = makeBuf("X: y\r\nContent-Length: abc\r\nStatus: 200\r\nContent-Length: 5\r\n\r\n");
    mprAddRoot(buf);
    tfalse(maParseCgiResponse(stream, buf, "CGI", 0, &location, &declared), "a bad Content-Length is refused");
    errorLength = stream->tx->length;

    mprPutStringToBuf(buf, "hello");
    maParseCgiResponse(stream, buf, "CGI", 0, &location, &declared);
    teqi(stream->tx->status, HTTP_CODE_BAD_GATEWAY, "reparsing the refused block must not change the status");
    teqz(stream->tx->length, errorLength, "reparsing the refused block must not change the length");
    mprRemoveRoot(buf);
    httpDestroyNet(stream->net);
    mprRemoveRoot(stream->net);
}

int main(int argc, char **argv)
{
    HttpHost  *host;
    HttpRoute *route;

    mprCreate(argc, argv, 0);
    httpCreate(HTTP_SERVER_SIDE | HTTP_CLIENT_SIDE);
    host = httpCreateHost();
    route = httpCreateRoute(host);
    httpSetHostDefaultRoute(host, route);
    httpAddRoute(host, route);
    httpFinalizeRoute(route);
    httpSetDefaultHost(host);
    mprAddRoot(host);
    endpoint = httpCreateEndpoint("127.0.0.1", 0, 0);
    httpAddHostToEndpoint(endpoint, host);
    mprAddRoot(endpoint);

    testFastNextRecord("Content-Length: 5000\r\n\r\n");
    testFastNextRecord("Status: 200\r\nContent-Length: 5\r\n\r\nhello");
    testFastNextRecord("Location: /a\r\n\r\n");
    testCgiSameBuffer();

    mprRemoveRoot(host);
    mprDestroy();
    return 0;
}

/*
    Copyright (c) Embedthis Pty Ltd. All Rights Reserved.
    This software is distributed under a commercial license. Consult the LICENSE.md
    distributed with this software for full details and copyrights.
 */
