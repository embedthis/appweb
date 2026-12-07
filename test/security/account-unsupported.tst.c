/**
    account-unsupported.tst.c - UserAccount and GroupAccount leave the account unchanged where it cannot change

    Windows has no setuid or setgid. The setters warn and keep the account that started the server: they must not
    record a user or group the server is not running as, and they must not fail a configuration that names the
    platform's symbolic web account.

    Copyright (c) All Rights Reserved. See details at the end of the file.
 */

/********************************** Includes **********************************/

#include    "testme.h"
#include    "appweb.h"

/************************************ Code ************************************/

static void testAccountUnchanged(void)
{
#if ME_UNIX_LIKE
    tskip("account changes are supported on this platform");
#else
    Http    *http;
    cchar   *user, *group;

    http = HTTP;
    user = http->user;
    group = http->group;
    teqi(httpSetUserAccount("alice"), 0);
    teqi(httpSetGroupAccount("staff"), 0);
    ttrue(http->user == user, "an unsupported UserAccount must not be recorded");
    ttrue(http->group == group, "an unsupported GroupAccount must not be recorded");
    teqi(httpSetUserAccount("APPWEB"), 0);
    teqi(httpSetGroupAccount("HTTP"), 0);
    ttrue(http->user == user && http->group == group, "the symbolic web account is ignored");
#endif
}


int main(int argc, char **argv)
{
    mprCreate(argc, argv, 0);
    httpCreate(HTTP_SERVER_SIDE);
    testAccountUnchanged();
    mprDestroy();
    return 0;
}

/*
    Copyright (c) Embedthis Pty Ltd. All Rights Reserved.
    This software is distributed under a commercial license. Consult the LICENSE.md
    distributed with this software for full details and copyrights.
 */
