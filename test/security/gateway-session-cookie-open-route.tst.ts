/*
    gateway-session-cookie-open-route.tst.ts - This server's live session cookie stays out of every gateway
 */

import {Config} from '@embedthis/ejscript'
import {tget, ttrue} from '@embedthis/testme'

const HTTP = tget('TM_HTTP') || 'http://127.0.0.1:4100'

//  Mint a live session on an XSRF route
let minted = await fetch(HTTP + '/action/sessionXsrfTest')
await minted.text()
ttrue(minted.status == 200)
let session = minted.headers.getSetCookie().map(c => c.split(';')[0]).find(c => c.startsWith('-http-session-='))
ttrue(session != null, 'an XSRF route must set the session cookie')
let id = session!.split('=')[1]
ttrue(/::http.session::[0-9a-f]{32}$/.test(id), 'the cookie must carry a session id of this server')

async function environment(path: string, cookie: string): Promise<string> {
    let response = await fetch(HTTP + path, {headers: {Cookie: cookie}})
    let body = await response.text()
    if (response.status != 200) {
        console.log(`${path} answered ${response.status}: ${body}`)
    }
    ttrue(response.status == 200)
    return body
}

//  The proxy handler is not built on Windows
let paths = ['/cgiProgram.cgi?SWITCHES=-e']
if (Config.OS != 'windows') {
    paths.push('/proxy/cgiProgram.cgi?SWITCHES=-e')
}
for (let path of paths) {
    //  The live session of this server is kept back on an open route
    let body = await environment(path, `${session}; theme=dark`)
    if (body.includes(id) || !body.includes('HTTP_COOKIE=theme=dark')) {
        console.log(body)
    }
    ttrue(!body.includes(id), `${path} must not receive this server's live session id`)
    ttrue(body.includes('HTTP_COOKIE=theme=dark'), `${path} must still receive the other cookies`)

    //  A same-named cookie that is not a session here passes, so a chained Appweb backend keeps its own sessions
    body = await environment(path, '-http-session-=SESSIONSECRET; theme=dark')
    ttrue(body.includes('SESSIONSECRET'), `${path} must pass a same-named cookie that is not a session of this server`)
}

//  The minted session is unaffected by having been looked up
let again = await fetch(HTTP + '/action/sessionXsrfTest', {headers: {Cookie: session!}})
await again.text()
ttrue(again.status == 200)
ttrue(!again.headers.getSetCookie().some(c => c.startsWith('-http-session-=')), 'the live session must still be valid')
