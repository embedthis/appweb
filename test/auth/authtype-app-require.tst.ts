/*
    authtype-app-require.tst.ts - A Require under AuthType app must not start, because nothing enforces it
 */

import {ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from '../security/server'

const PORT = 51110
//  alice:example.com:alice1 as MD5
const USERS = ['AuthRealm example.com', 'Role admin manage', 'User alice 65ab8e89c84b98724ba642df0c1c5f2b admin']

function configure(name: string, lines: string[]): {work: string, conf: string} {
    let work = workDir(name)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(resolve(work, 'web', 'private'), {recursive: true})
    writeFileSync(resolve(work, 'web', 'index.html'), 'INDEX\n')
    writeFileSync(resolve(work, 'web', 'private', 's.html'), 'SECRET\n')
    let conf = resolve(work, 'appweb.conf')
    writeFileSync(conf, [
        `ErrorLog ${work}/error.log level=2`,
        `Listen 127.0.0.1:${PORT}`,
        `Documents ${work}/web`,
        ...USERS,
        ...lines,
        '',
    ].join('\n'))
    return {work, conf}
}

async function startupError(name: string, lines: string[]): Promise<string | null> {
    let {work, conf} = configure(name, lines)
    let server = spawnServer(['--config', conf])
    let killed = false
    try {
        let timer = setTimeout(() => {
            killed = true
            server.kill('SIGKILL')
        }, 5000)
        let error = server.stderr ? await new Response(server.stderr).text() : ''
        let status = await server.exited
        clearTimeout(timer)
        //  Diagnostics go to the ErrorLog, not only to stderr
        let log = resolve(work, 'error.log')
        if (existsSync(log)) {
            error += readFileSync(log, 'utf8')
        }
        return killed || status == 0 ? null : error
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
        await waitForPortFree(PORT)
    }
}

async function fetchStatus(path: string, method = 'GET'): Promise<number> {
    //  The server closes the connection after an error response; a reused keep-alive socket may race that close
    for (let attempt = 0; ; attempt++) {
        try {
            let response = await fetch(`http://127.0.0.1:${PORT}${path}`, {method, headers: {Connection: 'close'},
                keepalive: false, signal: AbortSignal.timeout(5000)})
            await response.text()
            return response.status
        } catch (err) {
            if (attempt >= 2) {
                throw err
            }
        }
    }
}

ttrue(await waitForPortFree(PORT))

//  Require after AuthType app: refused, naming the type
let error = await startupError('authtype-app-require', [
    '<Route ^/private/>',
    '    AuthType app example.com',
    '    Require role admin',
    '</Route>',
])
ttrue(error != null, 'Require role under AuthType app must be refused at startup (it is enforced by nobody)')
ttrue(error == null || error.includes('AuthType app'), 'the diagnostic must name AuthType app')

//  Require before AuthType app: the same policy, refused at the AuthType line
error = await startupError('authtype-app-require-first', [
    '<Route ^/private/>',
    '    Require role admin',
    '    AuthType app example.com',
    '</Route>',
])
ttrue(error != null, 'AuthType app after a Require must be refused at startup')

//  Inherited requirement: a nested AuthType app under a protected route silently drops enforcement
error = await startupError('authtype-app-require-nested', [
    '<Route ^/private/>',
    '    AuthType basic example.com',
    '    Require role admin',
    '    <Route ^/private/sub/>',
    '        AuthType app example.com',
    '    </Route>',
    '</Route>',
])
ttrue(error != null, 'AuthType app inheriting a Require must be refused at startup')

//  Control: AuthType app alone still parses, and Require under a protocol type is enforced
let {work, conf} = configure('authtype-app-ok', [
    '<Route ^/private/>',
    '    AuthType basic example.com',
    '    Require role admin',
    '</Route>',
    '<Route ^/app/>',
    '    AuthType app example.com',
    '</Route>',
])
let server = spawnServer(['--config', conf])
try {
    ttrue(await waitForServer(PORT), 'the control configuration must start')
    ttrue(await fetchStatus('/private/s.html') == 401, 'Require role under AuthType basic challenges')
} finally {
    server.kill('SIGKILL')
    await removeDir(work, server.exited)
}
ttrue(await waitForPortFree(PORT))
