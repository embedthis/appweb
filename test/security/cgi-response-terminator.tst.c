/*
    cgi-response-terminator.tst.c - A CGI response header block ends at its first blank line

    A program may end its headers with a bare LF blank line and later write body bytes containing a CRLF blank line.
    The headers end at the first blank line, so the body must start there and nothing between the two may be dropped.
 */

/********************************* Includes ***********************************/

#include "testme.h"
#define ME_COM_FAST 1
/* Match the generated product build: these switches affect the Http structure layout. */
#define ME_HTTP_HTTP2 1
#define ME_HTTP_WEB_SOCKETS 1
#include "appweb.h"

/************************************ Code ************************************/

/*
    Parse "output" as the program's whole output and return the body that remains
 */
static cchar *parse(cchar *output, cchar *contentType)
{
    HttpNet    *net;
    HttpStream *stream;
    MprBuf     *buf;
    MprOff     declared;
    cchar      *body;
    bool       rc;

    net = httpCreateNet(0, 0, 1, 0);
    net->ip = sclone("127.0.0.1");
    stream = httpCreateStream(net, 0);
    httpCreateRx(stream);
    httpCreateTx(stream, 0);
    mprAddRoot(net);
    mprAddRoot(stream);

    buf = mprCreateBuf(256, -1);
    mprAddRoot(buf);
    mprPutStringToBuf(buf, output);

    declared = -1;
    rc = maParseCgiResponse(stream, buf, "CGI", 1, NULL, &declared);
    ttrue(rc, "the header block must parse");
    tfalse(stream->error, "the header block must not be refused");
    ttrue(smatch(httpGetTxHeader(stream, "Content-Type"), contentType), "the header before the blank line is applied");
    body = sclone(mprGetBufStart(buf));

    mprRemoveRoot(buf);
    httpDestroyNet(net);
    mprRemoveRoot(stream);
    mprRemoveRoot(net);
    return body;
}


static void check(cchar *output, cchar *expected, cchar *what)
{
    cchar *body;

    body = parse(output, "text/plain");
    ttrue(smatch(body, expected), "%s: body is \"%s\"", what, body);
}


int main(int argc, char **argv)
{
    mprCreate(argc, argv, 0);
    httpCreate(HTTP_SERVER_SIDE | HTTP_CLIENT_SIDE);

    check("Content-Type: text/plain\n\nline1\nUSERDATA\r\n\r\ntail", "line1\nUSERDATA\r\n\r\ntail",
        "an LF blank line before a CRLF blank line ends the headers");
    check("Content-Type: text/plain\r\n\r\nline1\n\ntail", "line1\n\ntail",
        "a CRLF blank line before an LF blank line ends the headers");
    check("Content-Type: text/plain\r\n\r\nbody", "body", "CRLF headers");
    check("Content-Type: text/plain\n\nbody", "body", "LF headers");

    mprDestroy();
    return 0;
}

/*
    Copyright (c) Embedthis Pty Ltd. All Rights Reserved.
    This software is distributed under a commercial license. Consult the LICENSE.md
    distributed with this software for full details and copyrights.
 */
