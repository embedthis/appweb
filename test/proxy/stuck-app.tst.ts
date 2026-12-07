/*
    stuck-app.tst.ts - A launched proxy backend that ignores SIGTERM is killed, and shutdown waits for it

    Each launched backend ignores SIGTERM and is retired after one request (maxRequests=1). The retired backend must
    be sent SIGKILL when it has not exited after a grace period, so the processes do not accumulate, and the server
    must not exit while a backend it started is still running.
 */

import {ttrue} from '@embedthis/testme'
import {chmodSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, spawnServer, waitForServer} from '../security/server'

const PORT = 4706
const BACKEND = 4707
const WORK = resolve(TESTDIR, 'tmp/proxy-stuck-app')
const PIDS = resolve(WORK, 'pids')

function alive(pid: number): boolean {
    try {
        process.kill(pid, 0)
        return true
    } catch {
        return false
    }
}

function launched(): number[] {
    return existsSync(PIDS) ? readFileSync(PIDS, 'utf8').split('\n').filter(Boolean).map(Number) : []
}

async function waitUntilGone(pid: number, timeout: number): Promise<boolean> {
    for (let started = Date.now(); Date.now() - started < timeout; ) {
        if (!alive(pid)) {
            return true
        }
        await Bun.sleep(100)
    }
    return !alive(pid)
}

async function get(): Promise<number> {
    let response = await fetch(`http://127.0.0.1:${PORT}/proxy-stuck/index.html`, {signal: AbortSignal.timeout(30000)})
    await response.text()
    return response.status
}

rmSync(WORK, {recursive: true, force: true})
mkdirSync(WORK, {recursive: true})
writeFileSync(resolve(WORK, 'backend.ts'), [
    `process.on('SIGTERM', () => {})`,
    `Bun.serve({hostname: '127.0.0.1', port: ${BACKEND}, fetch: () => new Response('backend')})`,
    ``,
].join('\n'))
writeFileSync(resolve(WORK, 'stubborn.sh'),
    `#!/bin/sh\necho $$ >> ${PIDS}\nexec ${process.execPath} ${WORK}/backend.ts\n`)
chmodSync(resolve(WORK, 'stubborn.sh'), 0o755)
writeFileSync(resolve(WORK, 'appweb.conf'), [
    `ErrorLog ${WORK}/error.log level=2`,
    `Listen 127.0.0.1:${PORT}`,
    `Documents ${TESTDIR}/web`,
    `ExitTimeout 20secs`,
    ``,
    `<Route ^/proxy-stuck/(.*)$>`,
    `    Reset pipeline`,
    `    SetHandler proxyHandler`,
    `    Prefix /proxy-stuck`,
    `    ProxyConnect 127.0.0.1:${BACKEND} launch="${WORK}/stubborn.sh" min=0 max=1 maxRequests=1 multiplex=1 ` +
        `timeout=1min`,
    `</Route>`,
    ``,
].join('\n'))

//  The test must not leave a backend behind whatever happens
process.on('exit', () => {
    for (let pid of launched()) {
        try {
            process.kill(pid, 'SIGKILL')
        } catch {
        }
    }
})

let server = spawnServer(['--config', resolve(WORK, 'appweb.conf')], {stderr: 'ignore'})
try {
    ttrue(await waitForServer(PORT))

    ttrue(await get() == 200)
    let first = launched()
    ttrue(first.length == 1, `one backend launched, saw ${first.length}`)

    //  Retired after its one request: ignores SIGTERM, so must be sent SIGKILL
    ttrue(await waitUntilGone(first[0], 10000), 'the backend that ignored SIGTERM must be killed')

    //  A second backend is retired too, and shutdown must wait for it
    ttrue(await get() == 200)
    let second = launched()[1]
    ttrue(second !== undefined, 'a second backend launched')

    server.kill('SIGTERM')
    await server.exited
    ttrue(!alive(second), 'the server must not exit while a launched backend is running')
} finally {
    server.kill('SIGKILL')
    await server.exited
    rmSync(WORK, {recursive: true, force: true})
}
