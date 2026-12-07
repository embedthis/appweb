/*
    var-names.tst.ts - FastCGI parameter names are upper case with underscores, as for CGI

    RFC 3875 4.1.18 names the variable for a request header by upper casing it and mapping '-' to '_'. An application
    reading $_SERVER['HTTP_HOST'] or HTTP_USER_AGENT must find the header however the client spelled it.
 */

import {tfalse, tget, ttrue} from '@embedthis/testme'
import {dechunk} from '../security/raw'
import {exchange} from '../security/wire'

const PORT = Number(tget('TM_HTTP_PORT') || '4100')

let reply = await exchange(PORT, 'GET /fast-bin/fastProgram?mixedCase=1&SWITCHES=-e HTTP/1.1\r\nHost: 127.0.0.1\r\n' +
    'User-Agent: name-test\r\nX-Mixed-Case-Name: value\r\nConnection: close\r\n\r\n')
let body = dechunk(reply.text)
if (!body.includes('<P>HTTP_USER_AGENT=name-test</P>')) {
    console.log(body)
}
ttrue(body.includes('<P>HTTP_USER_AGENT=name-test</P>'))
ttrue(body.includes('<P>HTTP_X_MIXED_CASE_NAME=value</P>'))
ttrue(body.includes('<P>HTTP_HOST=127.0.0.1</P>'))
ttrue(body.includes('<P>CGI_MIXEDCASE=1</P>'))

//  No spelling the client chose survives
tfalse(/HTTP_User-Agent/.test(body))
tfalse(/HTTP_X-Mixed/.test(body))
tfalse(/HTTP_Host/.test(body))
tfalse(/CGI_mixed/.test(body))
