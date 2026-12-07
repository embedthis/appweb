/*
    session-cookie-same-value.tst.ts - A SessionCookie attribute value that is not recognized must stop the server
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

const PORT = 4549

/*
    Run appweb on a configuration file and return the diagnostic it exited with, or null if it started.
    A server that starts is killed; being killed is not a rejection.
 */
async function startup(name: string, file: string, text: string): Promise<string | null> {
    let work = workDir(name)
    let conf = resolve(work, file)
    let killed = false

    ttrue(await waitForPortFree(PORT), `port ${PORT} must be free before starting a server on it`)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    writeFileSync(conf, text)

    let server = spawnServer(['--config', conf])
    try {
        let timer = setTimeout(() => {
            killed = true
            server.kill('SIGKILL')
        }, 5000)
        let error = server.stderr ? await new Response(server.stderr).text() : ''
        let status = await server.exited
        clearTimeout(timer)
        if (!killed && status != 0 && /socket|address|bind|in use/i.test(error)) {
            ttrue(false, `the server could not start for a reason unrelated to the configuration: ${error.trim()}`)
        }
        return killed || status == 0 ? null : error
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
}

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

/*
    Start a server that must be accepted and return the Set-Cookie fields of a request that mints a session
 */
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

//  appweb.conf: every misspelt attribute value is refused, and the diagnostic names the directive
for (let [what, value] of [
    ['a capitalised SameSite policy', 'same=Strict'],
    ['a misspelt SameSite policy', 'same=strct'],
    ['a boolean that is not true or false', 'visible=yes'],
    ['a persist value that is not true or false', 'persist=yes'],
]) {
    let error = await startup('session-cookie-value', 'appweb.conf', conf([`XSRF on`, `SessionCookie ${value}`]))
    ttrue(error != null, `${what} (SessionCookie ${value}) must stop the server`)
    ttrue(error != null && error.includes('SessionCookie'), 'the diagnostic must name the directive')
}

//  JSON: the same policy value is refused by the other front end
let error = await startup('session-cookie-value-json', 'appweb.json', json({same: 'Strict'}))
ttrue(error != null, 'http.auth.session.same "Strict" must stop the server')
ttrue(error != null && error.includes('http.auth.session.same'), 'the diagnostic must name the property')

//  The accepted spellings select the policy they name, in both front ends
let cookies = await setCookies('session-cookie-strict', 'appweb.conf',
    conf([`XSRF on`, `SessionCookie same=strict visible=false persist=false`]))
ttrue(cookies.length >= 2, 'an XSRF route mints a session and an XSRF cookie')
ttrue(cookies.every(c => /SameSite=Strict/i.test(c)), 'SessionCookie same=strict must emit SameSite=Strict')
ttrue(cookies.every(c => /httponly/i.test(c)), 'visible=false keeps the cookies HttpOnly')

cookies = await setCookies('session-cookie-strict-json', 'appweb.json', json({same: 'strict'}))
ttrue(cookies.length >= 2, 'the JSON XSRF route mints a session and an XSRF cookie')
ttrue(cookies.every(c => /SameSite=Strict/i.test(c)), 'http.auth.session.same "strict" must emit SameSite=Strict')
