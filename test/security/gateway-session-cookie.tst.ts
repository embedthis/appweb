/*
    gateway-session-cookie.tst.ts - The session cookie Appweb consumed on an authenticated route stays out of the
    CGI and FastCGI environment, as it does for the proxy. Other cookies are passed, and an open route passes the
    Cookie header unchanged.
 */

import {tget, ttrue} from '@embedthis/testme'
import {Config} from '@embedthis/ejscript'

const HTTP = tget('TM_HTTP') || 'http://127.0.0.1:4100'
const AUTH = 'Basic ' + Buffer.from('joshua:pass1').toString('base64')
const COOKIE = '-http-session-=SESSIONSECRET; theme=dark'

async function environment(path: string, auth: boolean): Promise<string> {
    let headers: Record<string, string> = {Cookie: COOKIE}
    if (auth) {
        headers.Authorization = AUTH
    }
    let response = await fetch(HTTP + path, {headers})
    let body = await response.text()
    if (response.status != 200) {
        console.log(`${path} answered ${response.status}: ${body}`)
    }
    ttrue(response.status == 200)
    return body
}

function check(body: string) {
    if (body.includes('SESSIONSECRET') || !body.includes('HTTP_COOKIE=theme=dark')) {
        console.log(body)
    }
    ttrue(!body.includes('SESSIONSECRET'))
    ttrue(body.includes('HTTP_COOKIE=theme=dark'))
}

check(await environment('/auth-gateway/cgi/testScript', true))

if (Config.OS != 'windows') {
    check(await environment('/auth-gateway/fast/fastProgram?SWITCHES=-e', true))
}

//  An open route consumed no credential, so the program receives every cookie
ttrue((await environment('/cgiProgram.cgi', false)).includes('SESSIONSECRET'))
