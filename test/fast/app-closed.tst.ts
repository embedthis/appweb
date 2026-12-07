/*
    app-closed.tst.ts - A request is failed promptly when the FastCGI application closes its connection without
    ending the request

    The application is a listener that reads the request and drops the connection, as a crashed or restarted
    application does. The request must not wait for the inactivity timeout and must not hold the application slot, so
    a request after it is served by a new connection to the application. A GET is retried once on a new connection
    and, if that fails too, answered 502.
 */

import {teq, ttrue} from '@embedthis/testme'
import {TESTDIR, withServer} from '../security/server'

const PORT = 4701
const BACKEND = 4702
const WAIT = 6000

const FAST_VERSION = 1
const FAST_END_REQUEST = 3
const FAST_STDIN = 5
const FAST_STDOUT = 6

function record(type: number, id: number, content: Buffer): Buffer {
    let header = Buffer.alloc(8)
    header[0] = FAST_VERSION
    header[1] = type
    header.writeUInt16BE(id, 2)
    header.writeUInt16BE(content.length, 4)
    return Buffer.concat([header, content])
}

/*
    A FastCGI responder. The first "drops" connections are closed once their request has been read and the others
    are answered.
 */
function listen(drops: number): any {
    let state = new Map<any, Buffer>()
    let seen = 0
    return Bun.listen({
        hostname: '127.0.0.1',
        port: BACKEND,
        socket: {
            open(socket: any) {
                state.set(socket, Buffer.alloc(0))
            },
            data(socket: any, data: Buffer) {
                let pending = Buffer.concat([state.get(socket) || Buffer.alloc(0), data])
                while (pending.length >= 8) {
                    let length = pending.readUInt16BE(4)
                    let total = 8 + length + pending[6]
                    if (pending.length < total) {
                        break
                    }
                    let type = pending[1]
                    let id = pending.readUInt16BE(2)
                    pending = pending.subarray(total)
                    if (type == FAST_STDIN && length == 0) {
                        if (seen++ < drops) {
                            socket.end()
                            return
                        }
                        let output = Buffer.from('Status: 200\r\nContent-Type: text/plain\r\n\r\nanswered')
                        let end = Buffer.alloc(8)
                        socket.write(Buffer.concat([
                            record(FAST_STDOUT, id, output),
                            record(FAST_END_REQUEST, id, end),
                        ]))
                    }
                }
                state.set(socket, pending)
            },
            close(socket: any) {
                state.delete(socket)
            },
        },
    })
}

async function get(): Promise<{status: number, elapsed: number}> {
    let started = Date.now()
    try {
        let response = await fetch(`http://127.0.0.1:${PORT}/fastc/index.html`, {signal: AbortSignal.timeout(WAIT)})
        await response.text()
        return {status: response.status, elapsed: Date.now() - started}
    } catch {
        return {status: 0, elapsed: Date.now() - started}
    }
}

const ROUTE = [
    '<Route ^/fastc/(.*)$>',
    '    Reset pipeline',
    '    SetHandler fastHandler',
    '    Prefix /fastc',
    `    Documents ${TESTDIR}/web`,
    `    FastConnect 127.0.0.1:${BACKEND} keep min=0 max=1 multiplex=1 wait=5secs`,
    '    Target run $1',
    '</Route>',
]

//  An application that always drops the connection: each request is answered 502, none holds the slot
await withServer('fast-app-closed', PORT, ROUTE, async () => {
    let listener = listen(1000)
    try {
        for (let i = 0; i < 2; i++) {
            let reply = await get()
            teq(reply.status, 502, `request ${i} must be answered 502`)
            ttrue(reply.elapsed < 3000, `request ${i} took ${reply.elapsed}ms`)
        }
    } finally {
        listener.stop(true)
    }
})

//  An application that drops one connection: the GET is retried on a new connection and served
await withServer('fast-app-closed-retry', PORT, ROUTE, async () => {
    let listener = listen(1)
    try {
        let reply = await get()
        teq(reply.status, 200)
        ttrue(reply.elapsed < 3000, `the retry took ${reply.elapsed}ms`)
    } finally {
        listener.stop(true)
    }
})
