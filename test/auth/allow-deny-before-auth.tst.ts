/*
    allow-deny-before-auth.tst.ts - A denied address is denied before its credentials are examined
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from '../security/server'

const PORT = 51111
const USERS = ['AuthRealm example.com', 'User alice 65ab8e89c84b98724ba642df0c1c5f2b admin']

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

let work = workDir('allow-deny-before-auth')
rmSync(work, {recursive: true, force: true})
for (let dir of ['after', 'before', 'allow']) {
    mkdirSync(resolve(work, 'web', dir), {recursive: true})
    writeFileSync(resolve(work, 'web', dir, 's.html'), 'SECRET\n')
}
writeFileSync(resolve(work, 'web', 'index.html'), 'INDEX\n')
let conf = resolve(work, 'appweb.conf')
writeFileSync(conf, [
    `ErrorLog ${work}/error.log level=2`,
    `Listen 127.0.0.1:${PORT}`,
    `Documents ${work}/web`,
    ...USERS,
    '<Route ^/after/>',
    '    AuthType basic example.com',
    '    Require valid-user',
    '    Deny from 127.0.0.1',
    '</Route>',
    '<Route ^/before/>',
    '    Deny from 127.0.0.1',
    '    AuthType basic example.com',
    '    Require valid-user',
    '</Route>',
    //  An allow list that excludes the client, written after AuthType
    '<Route ^/allow/>',
    '    AuthType basic example.com',
    '    Require valid-user',
    '    Order Allow,Deny',
    '    Allow from 192.0.2.10',
    '</Route>',
    '',
].join('\n'))

let server = spawnServer(['--config', conf])
try {
    ttrue(await waitForServer(PORT))
    ttrue(await fetchStatus('/index.html', undefined, 'HEAD') == 200)

    //  Control: Deny before AuthType denies everything from the client
    ttrue(await fetchStatus('/before/s.html') == 403)
    ttrue(await fetchStatus('/before/s.html', 'alice:wrong') == 403)
    ttrue(await fetchStatus('/before/s.html', 'alice:alice1') == 403)

    //  Deny after AuthType must behave the same: 403 whatever the credentials, with no 401/403 oracle
    ttrue(await fetchStatus('/after/s.html') == 403, 'a denied address without credentials is denied, not challenged')
    ttrue(await fetchStatus('/after/s.html', 'alice:wrong') == 403, 'a denied address with a wrong password is denied, not challenged')
    ttrue(await fetchStatus('/after/s.html', 'alice:alice1') == 403)

    ttrue(await fetchStatus('/allow/s.html') == 403, 'an address outside the allow list is denied, not challenged')
    ttrue(await fetchStatus('/allow/s.html', 'alice:wrong') == 403)
    ttrue(await fetchStatus('/allow/s.html', 'alice:alice1') == 403)
} finally {
    server.kill('SIGKILL')
    await removeDir(work, server.exited)
}
ttrue(await waitForPortFree(PORT))
