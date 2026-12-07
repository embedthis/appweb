/*
    backend-down-stall.tst.ts - A FastCGI or proxy backend that refuses connections fails at once

    Only a launched backend that is still starting is worth waiting for. With LimitWorkers 2, two requests to a
    gateway whose external backend is down must fail promptly and must not delay a static request. A port-less
    FastConnect names no external app, so without "launch" it must stop startup.
 */

import {tskip, ttrue} from '@embedthis/testme'
import {Config} from '@embedthis/ejscript'
import {existsSync, mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, waitForPortFree, withServer, workDir} from './server'

if (Config.OS == 'windows') {
    tskip('the proxy handler and FastCGI fixtures are not built on Windows')
    process.exit(0)
}
if (!existsSync(resolve(TESTDIR, '../build/bin/fastProgram'))) {
    tskip('FastCGI is not built')
    process.exit(0)
}

//  Nothing listens here
const DOWN = 4658
const LIMIT = 2000

async function timed(url: string): Promise<{status: number, elapsed: number}> {
    let start = Date.now()
    let status = await fetch(url, {signal: AbortSignal.timeout(20000)}).then(r => r.status).catch(() => 0)
    return {status, elapsed: Date.now() - start}
}

async function stall(name: string, port: number, gateway: (i: number) => string) {
    let url = `http://127.0.0.1:${port}`
    let pending = [1, 2].map(i => timed(url + gateway(i)))
    await Bun.sleep(300)
    let page = await timed(`${url}/index.html`)
    let results = await Promise.all(pending)
    console.log(`${name}: static ${page.status} in ${page.elapsed}ms, gateway ` +
        results.map(r => `${r.status} in ${r.elapsed}ms`).join(', '))
    ttrue(page.status == 200, `${name}: static request answers`)
    ttrue(page.elapsed < LIMIT, `${name}: static request is not held behind the down backend`)
    for (let r of results) {
        ttrue(r.status >= 500 && r.status < 600, `${name}: gateway request fails with a server error`)
        ttrue(r.elapsed < LIMIT, `${name}: gateway request fails at once`)
    }
}

ttrue(await waitForPortFree(DOWN), `port ${DOWN} has no listener`)

await withServer('backend-down-fast', 4656, [
    'AddHandler fastHandler php',
    `FastConnect 127.0.0.1:${DOWN}`,
], async () => {
    await stall('FastCGI', 4656, i => `/down${i}.php`)
})

await withServer('backend-down-proxy', 4657, [
    '<Route ^/proxy/(.*)$>',
    '    Reset pipeline',
    '    SetHandler proxyHandler',
    '    Prefix /proxy',
    `    ProxyConnect 127.0.0.1:${DOWN}`,
    '</Route>',
], async () => {
    await stall('Proxy', 4657, i => `/proxy/x${i}`)
})

/*
    Start a server on the FastConnect line and say whether it ran. A refused configuration exits nonzero
    before it listens.
 */
async function starts(name: string, port: number, connect: string): Promise<boolean> {
    let work = workDir(name)
    let conf = resolve(work, 'appweb.conf')
    ttrue(await waitForPortFree(port))
    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    writeFileSync(conf, [
        `ErrorLog ${work}/error.log level=2`,
        `Listen 127.0.0.1:${port}`,
        `Documents ${TESTDIR}/web`,
        `AddHandler fileHandler html`,
        `AddHandler fastHandler php`,
        connect,
        ``,
    ].join('\n'))
    let server = spawnServer(['--config', conf])
    try {
        for (let i = 0; i < 40; i++) {
            if (server.exitCode != null) {
                ttrue(server.exitCode != 0, `${name}: a refused configuration exits with an error`)
                return false
            }
            let url = `http://127.0.0.1:${port}/index.html`
            if (await fetch(url, {signal: AbortSignal.timeout(500)}).then(() => true).catch(() => false)) {
                return true
            }
            await Bun.sleep(250)
        }
        ttrue(false, `${name}: the server neither started nor exited`)
        return false
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
}

ttrue(await starts('fast-connect-launch', 4659, 'FastConnect 127.0.0.1 launch'),
    'a port-less FastConnect with launch starts')
ttrue(!(await starts('fast-connect-portless', 4659, 'FastConnect 127.0.0.1')),
    'a port-less FastConnect without launch stops startup')
