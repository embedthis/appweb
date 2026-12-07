/*
    connection-listed.tst.ts - Backend response fields named in its Connection header are not relayed

    A field a backend names in Connection is meant for the hop between the backend and the proxy (RFC 9110 7.6.1).
    It must not reach the client, and the fields it does not name must.
 */

import {teq, ttrue} from '@embedthis/testme'
import {TESTDIR, withServer} from '../security/server'

const PORT = 4704
const BACKEND = 4705

const REPLY = [
    'HTTP/1.1 200 OK',
    'Connection: keep-alive, X-Internal-Secret,  x-other-hop',
    'X-Internal-Secret: backend-only',
    'X-Other-Hop: 1',
    'X-Kept: yes',
    'Content-Type: text/plain',
    'Content-Length: 2',
    '',
    'ok',
].join('\r\n')

await withServer('proxy-connection-listed', PORT, [
    '<Route ^/proxy-conn/(.*)$>',
    '    Reset pipeline',
    '    Prefix /proxy-conn',
    '    AddHandler proxyHandler ""',
    `    ProxyConnect 127.0.0.1:${BACKEND} multiplex=unlimited timeout=20secs min=0 max=1`,
    '</Route>',
], async () => {
    let backend = Bun.listen({
        hostname: '127.0.0.1',
        port: BACKEND,
        socket: {
            data(socket: any) {
                socket.write(REPLY)
            },
        },
    })
    try {
        let response = await fetch(`http://127.0.0.1:${PORT}/proxy-conn/index.html`,
            {signal: AbortSignal.timeout(20000)})
        teq(response.status, 200)
        teq(await response.text(), 'ok')
        ttrue(response.headers.get('x-internal-secret') == null, 'a field named in Connection was relayed')
        ttrue(response.headers.get('x-other-hop') == null, 'a second field named in Connection was relayed')
        teq(response.headers.get('x-kept'), 'yes')
        teq(response.headers.get('x-proxied'), 'true')
    } finally {
        backend.stop(true)
    }
})
