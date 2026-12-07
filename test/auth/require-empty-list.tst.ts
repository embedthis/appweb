/*
    require-empty-list.tst.ts - A Require that names no role, ability or user must not start
 */

import {ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from '../security/server'

const PORT = 51113
//  alice:example.com:alice1 (role admin) and eve:example.com:eve1 (no roles) as MD5
const USERS = ['AuthRealm example.com', 'Role admin manage', 'User alice 65ab8e89c84b98724ba642df0c1c5f2b admin',
    'User eve 89972004f68fb2760a51bf9da898c213']

function configure(name: string, lines: string[], json = false): {work: string, conf: string} {
    let work = workDir(name)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(resolve(work, 'web', 'private'), {recursive: true})
    writeFileSync(resolve(work, 'web', 'index.html'), 'INDEX\n')
    writeFileSync(resolve(work, 'web', 'private', 's.html'), 'SECRET\n')
    let conf = resolve(work, json ? 'appweb.json' : 'appweb.conf')
    if (json) {
        writeFileSync(conf, lines.join('\n'))
    } else {
        writeFileSync(conf, [
            `ErrorLog ${work}/error.log level=2`,
            `Listen 127.0.0.1:${PORT}`,
            `Documents ${work}/web`,
            ...USERS,
            ...lines,
            '',
        ].join('\n'))
    }
    return {work, conf}
}

async function startupError(name: string, lines: string[], json = false): Promise<string | null> {
    let {work, conf} = configure(name, lines, json)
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

async function fetchStatus(path: string, credentials?: string, method = 'GET'): Promise<number> {
    let headers: Record<string, string> = {Connection: 'close'}
    if (credentials) {
        headers.Authorization = 'Basic ' + Buffer.from(credentials).toString('base64')
    }
    //  The server closes the connection after an error response; a reused keep-alive socket may race that close
    for (let attempt = 0; ; attempt++) {
        try {
            let response = await fetch(`http://127.0.0.1:${PORT}${path}`, {method, headers, keepalive: false, signal: AbortSignal.timeout(5000)})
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

for (let kind of ['role', 'ability', 'user']) {
    let error = await startupError(`require-empty-${kind}`, [
        '<Route ^/private/>',
        '    AuthType basic example.com',
        `    Require ${kind}`,
        '</Route>',
    ])
    ttrue(error != null, `Require ${kind} with no names must be refused at startup`)
}

let work = workDir('require-empty-json')
let error = await startupError('require-empty-json', [
    '{ http: {',
    `    documents: '${work}/web',`,
    `    server: { listen: [ 'http://127.0.0.1:${PORT}' ] },`,
    `    auth: { realm: 'example.com', roles: { admin: ['manage'] },`,
    `        users: { alice: { password: '65ab8e89c84b98724ba642df0c1c5f2b', roles: ['admin'] },`,
    `                 eve: { password: '89972004f68fb2760a51bf9da898c213' } } },`,
    `    routes: [ { pattern: '^/private/', auth: { type: 'basic', require: { roles: [] } } } ]`,
    '} }',
], true)
ttrue(error != null, 'auth.require.roles: [] must be refused at startup')

//  Control: a named role is accepted and enforced
let {conf} = configure('require-role-ok', [
    '<Route ^/private/>',
    '    AuthType basic example.com',
    '    Require role admin',
    '</Route>',
])
work = workDir('require-role-ok')
let server = spawnServer(['--config', conf])
try {
    ttrue(await waitForServer(PORT))
    ttrue(await fetchStatus('/private/s.html') == 401)
    ttrue(await fetchStatus('/private/s.html', 'eve:eve1') == 403, 'a user without the role is refused')
    ttrue(await fetchStatus('/private/s.html', 'alice:alice1', 'HEAD') == 200)
} finally {
    server.kill('SIGKILL')
    await removeDir(work, server.exited)
}
ttrue(await waitForPortFree(PORT))
