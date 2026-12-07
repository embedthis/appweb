/*
    allow-deny-address.tst.ts - An Allow or Deny address that can never match the client must not start the server

    Invariant 2: a configuration error that affects access control stops startup. The client address is matched
    as the exact numeric text of the peer address, so a network, prefix or host name in Allow or Deny never
    matches. A Deny written that way denied nobody, with no diagnostic.
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, withServer, workDir} from '../security/server'

const PORT = 7210

async function reject(name: string, directives: string[]): Promise<string | null> {
    let work = workDir(name)
    let conf = resolve(work, 'appweb.conf')

    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    writeFileSync(conf, [`Listen 127.0.0.1:${PORT}`, `Documents ${TESTDIR}/web`, ...directives, ``].join('\n'))

    let killed = false
    let server = spawnServer(['--config', conf])
    try {
        let timer = setTimeout(() => {
            killed = true
            server.kill('SIGKILL')
        }, 5000)
        let error = server.stderr ? await new Response(server.stderr).text() : ''
        let status = await server.exited
        clearTimeout(timer)
        return killed || status == 0 ? null : error
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
}

async function status(path: string): Promise<number> {
    let response = await fetch(`http://127.0.0.1:${PORT}${path}`, {signal: AbortSignal.timeout(5000)})
    await response.text()
    return response.status
}

for (let spec of ['127.0.0.0/8', 'localhost', '127.0.0', 'ALLx']) {
    let error = await reject('allow-deny-address', [`<Route ^/private/>`, `    Deny from ${spec}`, `</Route>`])
    ttrue(error != null, `Deny from ${spec} must be rejected at startup`)
    ttrue(error != null && error.includes(spec), 'the diagnostic must name the address')
}
let error = await reject('allow-deny-address', [`Order Allow,Deny`, `Allow from 10.0.0.0/8`])
ttrue(error != null, 'Allow from a network must be rejected at startup')

//  Accepted forms still restrict: "all" in any case, and an IPv4-mapped spelling of the IPv4 client
await withServer('allow-deny-address-ok', PORT, [
    `<Route ^/auth/digest/>`,
    `    Deny from ALL`,
    `</Route>`,
    `<Route ^/auth/form/>`,
    `    Deny from ::ffff:127.0.0.1`,
    `</Route>`,
], async () => {
    ttrue(await status('/index.html') == 200, 'an unrestricted URI is served')
    ttrue(await status('/auth/digest/digest.html') == 403, 'Deny from ALL denies everyone')
    ttrue(await status('/auth/form/index.html') == 403, 'an IPv4-mapped IPv6 Deny matches the IPv4 client')
})
