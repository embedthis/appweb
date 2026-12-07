/*
    proxy-status-zero.tst.ts - A backend that closes a reused connection without responding yields 502, not status 0
 */

import {tskip, ttrue} from '@embedthis/testme'
import {Config} from '@embedthis/ejscript'
import {BACKEND, exchange} from './proxy'

if (Config.OS == 'windows') {
    tskip('the proxy handler is not built on Windows, so the /badproxy/ route does not exist')
    process.exit(0)
}

const OK = 'HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 3\r\n\r\nOK\n'

let connections = 0
let server = Bun.listen({
    hostname: '127.0.0.1',
    port: BACKEND,
    socket: {
        open(socket: any) {
            connections++
            socket.data = {requests: 0}
        },
        data(socket: any, data: Buffer) {
            if (!data.toString('latin1').includes('\r\n\r\n')) {
                return
            }
            socket.data.requests++
            if (socket.data.requests == 1) {
                //  Keep-alive response so the proxy pools this connection
                socket.write(OK)
            } else {
                //  The reused connection is closed without a status line
                socket.end()
            }
        },
    },
})

try {
    let first = await exchange('GET /badproxy/one HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n')
    ttrue(/^HTTP\/1\.1 200 /.test(first), 'first request through the pooled backend: ' + first.split('\r\n')[0])

    //  Reuses the pooled backend connection, which the backend closes without answering
    let second = await exchange('GET /badproxy/two HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n')
    let line = second.split('\r\n')[0]
    ttrue(!/^HTTP\/1\.1 0 /.test(line), 'status line must carry a three digit status: ' + JSON.stringify(line))
    ttrue(/^HTTP\/1\.1 502 /.test(line), 'backend closed before responding must yield 502: ' + JSON.stringify(line))
} finally {
    server.stop(true)
    await Bun.sleep(250)
}
