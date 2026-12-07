/*
    proxy-upgrade-deferred.tst.ts - A WebSocket upgrade through a proxy whose backend is still starting completes
 */

import {tskip, ttrue} from '@embedthis/testme'
import {Config} from '@embedthis/ejscript'
import {chmodSync, mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

if (Config.OS == 'windows') {
    tskip('the proxy handler is not built on Windows')
    process.exit(0)
}

const PORT = 4700
const BACKEND = 4701
const WORK = workDir('proxy-upgrade-deferred')

ttrue(await waitForPortFree(PORT))
ttrue(await waitForPortFree(BACKEND))
rmSync(WORK, {recursive: true, force: true})
mkdirSync(WORK, {recursive: true})
writeFileSync(resolve(WORK, 'backend.ts'), [
    `Bun.serve({hostname: '127.0.0.1', port: ${BACKEND},`,
    `    fetch(req, server) { return server.upgrade(req) ? undefined : new Response('backend') },`,
    `    websocket: {message(ws, message) { ws.send('echo ' + message) }}})`,
    ``,
].join('\n'))
writeFileSync(resolve(WORK, 'slow.sh'), `#!/bin/sh\nsleep 1\nexec ${process.execPath} ${WORK}/backend.ts\n`)
chmodSync(resolve(WORK, 'slow.sh'), 0o755)
writeFileSync(resolve(WORK, 'appweb.conf'), [
    `ErrorLog ${WORK}/error.log level=2`,
    `Listen 127.0.0.1:${PORT}`,
    `Documents ${TESTDIR}/web`,
    `ExitTimeout 10secs`,
    ``,
    `<Route ^/proxy/(.*)$>`,
    `    Reset pipeline`,
    `    SetHandler proxyHandler`,
    `    Prefix /proxy`,
    `    ProxyConnect 127.0.0.1:${BACKEND} launch="${WORK}/slow.sh" min=0 max=1 multiplex=unlimited timeout=1min`,
    `</Route>`,
    ``,
].join('\n'))

let server = spawnServer(['--config', resolve(WORK, 'appweb.conf')], {stderr: 'ignore'})
try {
    ttrue(await waitForServer(PORT))
    let reply = await new Promise<string>(done => {
        let ws = new WebSocket(`ws://127.0.0.1:${PORT}/proxy/ws`)
        let timer = setTimeout(() => done('timeout'), 10000)
        ws.onopen = () => ws.send('hello')
        ws.onmessage = event => {
            clearTimeout(timer)
            ws.close()
            done(String(event.data))
        }
        ws.onerror = () => {
            clearTimeout(timer)
            done('error')
        }
    })
    ttrue(reply == 'echo hello', `the upgrade through a starting backend tunnels messages, got ${reply}`)
} finally {
    server.kill('SIGTERM')
    await Promise.race([server.exited, Bun.sleep(12000)])
    server.kill('SIGKILL')
    await removeDir(WORK, server.exited)
}
