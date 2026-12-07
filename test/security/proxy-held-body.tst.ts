/*
    proxy-held-body.tst.ts - A client that trickles a request body must not hold a proxy backend connection

    Sibling of gateway-trickle-body.tst.ts for the proxy handler. With the default ProxyConnect settings (max=1,
    multiplex=1) a request that acquired its backend slot at open made every other request on the route wait for
    the proxy wait timeout and receive 503 while one client sent its body slowly.
 */

import {Config} from '@embedthis/ejscript'
import {tskip, ttrue} from '@embedthis/testme'
import {withServer} from './server'

if (Config.OS == 'windows') {
    tskip('the proxy handler is not built on Windows')
    process.exit(0)
}

const PORT = 4730
const BACKEND_PORT = 4731

/*
    Minimal backend: answers GET at once and reads a POST body in full before answering.
 */
const backend = Bun.serve({
    hostname: '127.0.0.1', port: BACKEND_PORT,
    async fetch(req) {
        if (req.method == 'POST') {
            await req.arrayBuffer()
            return new Response('posted')
        }
        return new Response('ok')
    },
})

/*
    Open a connection that sends the start of a POST and then stops. The returned closer ends it.
 */
async function trickle(port: number, path: string): Promise<() => void> {
    let header = `POST ${path} HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 1000\r\n` +
        `Content-Type: application/octet-stream\r\n\r\nAAAAAAAAAA`
    let socket = await Bun.connect({
        hostname: '127.0.0.1', port,
        socket: {data() {}, open(s) { s.write(header) }, error() {}, close() {}},
    })
    await Bun.sleep(300)
    return () => socket.end()
}

async function timed(url: string): Promise<{status: number, elapsed: number}> {
    let start = Date.now()
    let status = await fetch(url, {signal: AbortSignal.timeout(15000)}).then(r => r.status).catch(() => 0)
    return {status, elapsed: Date.now() - start}
}

try {
    await withServer('proxy-held-body', PORT, [
        `LimitRequestForm 64K`,
        `<Route ^/proxy/(.*)$>`,
        `    Reset pipeline`,
        `    SetHandler proxyHandler`,
        `    Prefix /proxy`,
        `    Methods add POST`,
        `    ProxyConnect 127.0.0.1:${BACKEND_PORT} timeout=3secs`,
        `</Route>`,
    ], async () => {
        let base = `http://127.0.0.1:${PORT}`
        ttrue((await timed(base + '/proxy/warm')).status == 200)

        let close = await trickle(PORT, '/proxy/slow')
        try {
            let r = await timed(base + '/proxy/other')
            if (r.status != 200) {
                console.log(`a trickling POST held the only proxy backend slot: ${r.status} after ${r.elapsed} ms`)
            }
            ttrue(r.status == 200)
            ttrue(r.elapsed < 2000)
        } finally {
            close()
        }
        //  The held body still reaches the backend once complete
        let response = await fetch(base + '/proxy/post', {method: 'POST', body: 'hello'})
        ttrue(response.status == 200)
        ttrue((await response.text()) == 'posted')
    })
} finally {
    backend.stop(true)
}
