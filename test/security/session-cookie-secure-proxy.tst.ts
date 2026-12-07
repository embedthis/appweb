/*
    session-cookie-secure-proxy.tst.ts - SessionCookie secure=true issues Secure cookies on a plain listener
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

const PORT = 4556

function conf(directives: string[]): string {
    return [`Listen 127.0.0.1:${PORT}`, `Documents ${TESTDIR}/web`, `AddHandler fileHandler html txt`, ...directives, ``].join('\n')
}

function json(session: object): string {
    return JSON.stringify({http: {
        documents: `${TESTDIR}/web`,
        server: {listen: [`http://127.0.0.1:${PORT}`]},
        xsrf: true,
        auth: {session},
    }}, null, 4)
}

//  Start a server and return the Set-Cookie fields of a request that mints a session
async function setCookies(name: string, file: string, text: string): Promise<string[]> {
    let work = workDir(name)
    let path = resolve(work, file)

    ttrue(await waitForPortFree(PORT), `port ${PORT} must be free before starting a server on it`)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    writeFileSync(path, text)

    let server = spawnServer(['--config', path])
    try {
        if (!await waitForServer(PORT)) {
            let error = server.stderr ? await new Response(server.stderr).text() : ''
            ttrue(false, `server did not start: ${error}`)
            return []
        }
        let response = await fetch(`http://127.0.0.1:${PORT}/index.html`, {signal: AbortSignal.timeout(5000)})
        await response.text()
        ttrue(response.status == 200)
        return response.headers.getSetCookie()
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
}

let cookies = await setCookies('session-cookie-plain', 'appweb.conf', conf([`XSRF on`, `SessionCookie same=none`]))
ttrue(cookies.length >= 2, 'an XSRF route mints a session and an XSRF cookie')
ttrue(cookies.every(c => !/;\s*secure/i.test(c)), 'a plain listener issues no Secure attribute by default')
ttrue(cookies.every(c => /SameSite=Lax/i.test(c)), 'same=none falls back to Lax on a plain listener')

cookies = await setCookies('session-cookie-fronted', 'appweb.conf',
    conf([`XSRF on`, `SessionCookie secure=true same=none`]))
ttrue(cookies.length >= 2, 'a fronted XSRF route mints a session and an XSRF cookie')
ttrue(cookies.every(c => /;\s*secure/i.test(c)), 'SessionCookie secure=true issues the Secure attribute')
ttrue(cookies.every(c => /SameSite=None/i.test(c)), 'SessionCookie secure=true keeps SameSite=None')

cookies = await setCookies('session-cookie-fronted-json', 'appweb.json', json({secure: true, same: 'none'}))
ttrue(cookies.length >= 2, 'the JSON XSRF route mints a session and an XSRF cookie')
ttrue(cookies.every(c => /;\s*secure/i.test(c)), 'http.auth.session.secure issues the Secure attribute')
