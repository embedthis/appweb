/*
    fast-location-length.tst.c - A Content-Length after a FastCGI Location must not reframe the redirect page

    The server answers a gateway Location with its own 302 page. A Content-Length (or Status) header the app
    writes after the Location must not replace the length of that page: a mismatch puts the page's bytes
    after the declared end of the response, where a keep-alive peer reads them as the next response.

    Copyright (c) All Rights Reserved. See details at the end of the file.
 */

/********************************* Includes ***********************************/

#include "testme.h"
#include "appweb.h"

/*********************************** Locals ***********************************/

#define MAX_RESPONSE 16384
#define FIRST_WAIT   5000
#define TAIL_WAIT    1000

static cchar *host = "127.0.0.1";
static int   port;

/************************************ Code ************************************/

static ssize drain(MprSocket *sp, char *response, ssize len)
{
    MprTicks wait;
    ssize    started, nbytes;

    for (started = len; len < MAX_RESPONSE - 1; len += nbytes) {
        wait = (len == started) ? FIRST_WAIT : TAIL_WAIT;
        if (mprWaitForSingleIO((int) sp->fd, MPR_READABLE, wait) <= 0) {
            break;
        }
        if ((nbytes = mprReadSocket(sp, &response[len], MAX_RESPONSE - 1 - len)) <= 0) {
            break;
        }
    }
    response[len] = '\0';
    return len;
}


static cchar *probe(cchar *uri, cchar *switches)
{
    static char response[MAX_RESPONSE];
    MprSocket   *sp;
    char        request[1024];

    response[0] = '\0';
    if ((sp = mprCreateSocket()) == 0) {
        return response;
    }
    mprAddRoot(sp);
    if (mprConnectSocket(sp, host, port, 0) < 0) {
        mprRemoveRoot(sp);
        return response;
    }
    mprSetSocketBlockingMode(sp, 1);
    fmt(request, sizeof(request), "GET %s HTTP/1.1\r\nHost: x\r\nSWITCHES: %s\r\nConnection: close\r\n\r\n",
        uri, switches);
    mprWriteSocket(sp, request, slen(request));
    drain(sp, response, 0);
    mprCloseSocket(sp, 0);
    mprRemoveRoot(sp);
    return response;
}


static void checkLength(cchar *uri, cchar *switches, cchar *what)
{
    cchar *r, *body, *cl;
    int64 length;

    r = probe(uri, switches);
    tcontains(r, "302 Moved Temporarily", "%s must redirect", what);
    body = scontains(r, "\r\n\r\n");
    cl = scontains(r, "Content-Length: ");
    ttrue(body && cl, "%s must declare its length", what);
    if (body && cl) {
        length = stoi(cl + 16);
        teqz((ssize) length, slen(body + 4), "%s Content-Length must match the redirect page", what);
    }
}


int main(int argc, char **argv)
{
    mprCreate(argc, argv, 0);
    mprStart();
    port = tgeti("TM_HTTP_PORT", 4100);

    checkLength("/cgi-bin/cgiProgram", "-l /index.html -s 200", "CGI Location");
#if ME_UNIX_LIKE
    checkLength("/fast-bin/fastProgram", "-l /index.html -L 0", "FastCGI Location then Content-Length: 0");
    checkLength("/fast-bin/fastProgram", "-l /index.html -L 5000", "FastCGI Location then a long Content-Length");
#endif
    mprDestroy();
    return 0;
}

/*
    Copyright (c) Embedthis Pty Ltd. All Rights Reserved.
    This software is distributed under a commercial license. Consult the LICENSE.md
    distributed with this software for full details and copyrights.
 */
