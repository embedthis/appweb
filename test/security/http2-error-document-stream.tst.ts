/*
    http2-error-document-stream.tst.ts - An ErrorDocument served over HTTP/2 answers on the request's own stream
 */

import {teq, tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, rmSync, writeFileSync} from 'node:fs'
import net from 'node:net'
import {resolve} from 'node:path'
import {BIN, TESTDIR, spawnServer} from './server'

const PORT = 50010
const WORK = resolve(TESTDIR, 'tmp/http2-error-document-stream')
const CONF = resolve(WORK, 'appweb.conf')
const PREFACE = 'PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n'

interface Frame { type: number, flags: number, stream: number, payload: Buffer }

function frame(type: number, flags: number, stream: number, payload: Buffer): Buffer {
    let header = Buffer.alloc(9)
    header.writeUIntBE(payload.length, 0, 3)
    header[3] = type
    header[4] = flags
    header.writeUInt32BE(stream & 0x7fffffff, 5)
    return Buffer.concat([header, payload])
}

function literal(name: string, value: string): Buffer {
    let n = Buffer.from(name), v = Buffer.from(value)
    ttrue(n.length < 127 && v.length < 127)
    return Buffer.concat([Buffer.from([0, n.length]), n, Buffer.from([v.length]), v])
}

function request(path: string): Buffer {
    return Buffer.concat([literal(':method', 'GET'), literal(':scheme', 'http'), literal(':path', path),
        literal(':authority', `127.0.0.1:${PORT}`)])
}

/*
    Open an h2c connection and run a sequence of (bytes to send, milliseconds to wait) steps, returning all frames.
 */
async function h2(steps: [Buffer, number][]): Promise<Frame[]> {
    return await new Promise((resolvePromise, reject) => {
        let socket = net.connect(PORT, '127.0.0.1')
        let pending = Buffer.alloc(0)
        let frames: Frame[] = []
        socket.on('data', chunk => {
            pending = Buffer.concat([pending, chunk])
            while (pending.length >= 9) {
                let length = pending.readUIntBE(0, 3)
                if (pending.length < 9 + length) break
                frames.push({type: pending[3], flags: pending[4], stream: pending.readUInt32BE(5) & 0x7fffffff,
                    payload: Buffer.from(pending.subarray(9, 9 + length))})
                pending = pending.subarray(9 + length)
            }
        })
        socket.on('error', () => {})
        socket.on('close', () => resolvePromise(frames))
        socket.on('connect', async () => {
            socket.write(Buffer.concat([Buffer.from(PREFACE), frame(4, 0, 0, Buffer.alloc(0))]))
            for (let [data, wait] of steps) {
                socket.write(data)
                await Bun.sleep(wait)
            }
            socket.destroy()
            resolvePromise(frames)
        })
    })
}

async function waitForServer(): Promise<boolean> {
    for (let i = 0; i < 40; i++) {
        try {
            let response = await fetch(`http://127.0.0.1:${PORT}/index.html`, {signal: AbortSignal.timeout(500)})
            if (response.status > 0) return true
        } catch {}
        await Bun.sleep(250)
    }
    return false
}

if (!existsSync(BIN)) {
    tskip(`Skip test -- appweb is not built at ${BIN}`)
} else {
    rmSync(WORK, {recursive: true, force: true})
    mkdirSync(resolve(WORK, 'web/error'), {recursive: true})
    writeFileSync(resolve(WORK, 'web/index.html'), '<html>index</html>\n')
    writeFileSync(resolve(WORK, 'web/notFound.html'), '<html>NOTFOUND-DOC</html>\n')
    writeFileSync(CONF, [
        `ErrorLog ${WORK}/error.log level=4`,
        `Http2 on`,
        `Http2Cleartext on`,
        `Listen 127.0.0.1:${PORT}`,
        `Documents ${WORK}/web`,
        `AddHandler fileHandler html txt ""`,
        `LimitWorkers 2`,
        `<Route ^/error/>`,
        `    ErrorDocument 404 /notFound.html`,
        `</Route>`,
        ``,
    ].join('\n'))

    let server = spawnServer(['--config', CONF])
    try {
        ttrue(await waitForServer())

        let frames = await h2([
            [frame(1, 0x5, 1, request('/error/missing.html')), 1500],   // 404 on the ErrorDocument route
            [frame(6, 0x1, 0, Buffer.from('12345678')), 500],           // PING ACK: a stream-0 frame with flag 0x1
            [frame(1, 0x5, 3, request('/index.html')), 1000],           // the connection must still work
        ])
        let data = (stream: number) => frames.filter(f => f.type == 0 && f.stream == stream)
            .map(f => f.payload.toString()).join('')
        let goaway = frames.filter(f => f.type == 7)
        if (goaway.length) {
            console.log('GOAWAY: ' + goaway[0].payload.subarray(8).toString())
        }
        //  The error document is the response to stream 1, carried on stream 1
        ttrue(frames.some(f => f.type == 1 && f.stream == 1))
        ttrue(data(1).includes('NOTFOUND-DOC'))
        //  Nothing is ever sent on stream 0 but control frames, and no zombie stream exists to misroute a PING ACK
        teq(frames.filter(f => (f.type == 0 || f.type == 1) && f.stream == 0).length, 0)
        teq(goaway.length, 0)
        ttrue(data(3).includes('index'))
    } finally {
        server.kill('SIGTERM')
        await server.exited
        rmSync(WORK, {recursive: true, force: true})
    }
}
