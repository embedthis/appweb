/*
    stuck-app.tst.ts - A FastCGI application that ignores SIGTERM is killed, and shutdown waits for it

    Each launched application ignores SIGTERM and is retired after one request (maxRequests=1). The retired
    application must be sent SIGKILL when it has not exited after a grace period, so the processes do not accumulate,
    and the server must not exit while an application it started is still running.
 */

import {ttrue} from '@embedthis/testme'
import {chmodSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, spawnServer, waitForServer} from '../security/server'

const PORT = 4703
const WORK = resolve(TESTDIR, 'tmp/fast-stuck-app')
const PIDS = resolve(WORK, 'pids')
const FASTPROGRAM = BIN.replace(/appweb$/, 'fastProgram')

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

rmSync(WORK, {recursive: true, force: true})
mkdirSync(WORK, {recursive: true})
writeFileSync(resolve(WORK, 'stubborn.sh'), `#!/bin/sh\necho $$ >> ${PIDS}\ntrap '' TERM\nexec ${FASTPROGRAM}\n`)
chmodSync(resolve(WORK, 'stubborn.sh'), 0o755)
writeFileSync(resolve(WORK, 'appweb.conf'), [
    `ErrorLog ${WORK}/error.log level=2`,
    `Listen 127.0.0.1:${PORT}`,
    `Documents ${TESTDIR}/web`,
    `ExitTimeout 20secs`,
    ``,
    `<Route ^/fast-stuck/(.*)$>`,
    `    AddHandler fastHandler`,
    `    Prefix /fast-stuck`,
    `    Documents ${TESTDIR}/web`,
    `    FastConnect 127.0.0.1:0 launch="${WORK}/stubborn.sh" keep min=0 max=1 maxRequests=1 multiplex=1 wait=30secs`,
    `    Target run $1`,
    `</Route>`,
    ``,
].join('\n'))

//  The test must not leave an application behind whatever happens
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

    let response = await fetch(`http://127.0.0.1:${PORT}/fast-stuck/index.html`, {signal: AbortSignal.timeout(30000)})
    await response.text()
    ttrue(response.status == 200)
    let first = launched()
    ttrue(first.length == 1, `one application launched, saw ${first.length}`)

    //  Retired after its one request: ignores SIGTERM, so must be sent SIGKILL
    ttrue(await waitUntilGone(first[0], 10000), 'the application that ignored SIGTERM must be killed')

    //  A second application is retired too, and shutdown must wait for it
    response = await fetch(`http://127.0.0.1:${PORT}/fast-stuck/index.html`, {signal: AbortSignal.timeout(30000)})
    await response.text()
    ttrue(response.status == 200)
    let second = launched()[1]
    ttrue(second !== undefined, 'a second application launched')

    server.kill('SIGTERM')
    await server.exited
    ttrue(!alive(second), 'the server must not exit while a launched application is running')
} finally {
    server.kill('SIGKILL')
    await server.exited
    rmSync(WORK, {recursive: true, force: true})
}
