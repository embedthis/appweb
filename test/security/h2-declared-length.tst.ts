/*
    h2-declared-length.tst.ts - An HTTP/2 request's content-length is the same declared length HTTP/1 records.
 */

import {ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {END_HEADERS, END_STREAM, frame, hpackString, literal, literalIndexedName, PREFACE} from './h2'
import {TESTDIR, withServer, workDir} from './server'
import net from 'node:net'

const PORT = 4716
const WORK = workDir('h2-declared-length')
const PUTDIR = resolve(WORK, 'putdir')

interface Reply { status: number, data: string }

//  Split a body into DATA frames no larger than the default maximum frame size
function dataFrames(body: Buffer): Buffer[] {
    let frames: Buffer[] = []
    let offset = 0
    do {
        let chunk = body.subarray(offset, offset + FRAME)
        offset += chunk.length
        frames.push(frame(0, offset >= body.length ? END_STREAM : 0, 1, chunk))
    } while (offset < body.length)
    return frames
}

/*
    Send one request with a body and return the :status (decoded from the HPACK static table or a literal) and the
    DATA payload. The response header block is small and uses no dynamic table, so a static index or a literal with
    an indexed :status name are the only encodings seen.
 */
async function send(method: string, path: string, headers: [string, string][], body: Buffer): Promise<Reply> {
    let block = Buffer.concat([
        literalIndexedName(2, method),
        Buffer.from([0x86]),
        literalIndexedName(4, path),
        literalIndexedName(1, `127.0.0.1:${PORT}`),
        ...headers.map(([name, value]) => literal(name, value)),
    ])
    return await new Promise<Reply>(done => {
        let socket = net.connect(PORT, '127.0.0.1')
        let pending = Buffer.alloc(0)
        let reply: Reply = {status: 0, data: ''}
        let finish = () => { clearTimeout(timer); socket.destroy(); done(reply) }
        let timer = setTimeout(finish, 8000)
        socket.on('connect', () => {
            socket.write(Buffer.concat([Buffer.from(PREFACE), frame(4, 0, 0, Buffer.alloc(0)),
                frame(1, END_HEADERS, 1, block), ...dataFrames(body)]))
        })
        socket.on('data', chunk => {
            pending = Buffer.concat([pending, chunk])
            while (pending.length >= 9) {
                let length = pending.readUIntBE(0, 3)
                if (pending.length < 9 + length) {
                    break
                }
                let type = pending[3], flags = pending[4]
                let payload = pending.subarray(9, 9 + length)
                pending = pending.subarray(9 + length)
                if (type == 1 && reply.status == 0) {
                    const statics: Record<number, number> = {8: 200, 9: 204, 10: 206, 11: 304, 12: 400, 13: 404, 14: 500}
                    if (payload[0] & 0x80) {
                        reply.status = statics[payload[0] & 0x7f] || -1
                    } else {
                        //  Literal with indexed name 8 (:status), value length then digits
                        reply.status = Number(payload.subarray(2, 2 + payload[1]).toString())
                    }
                }
                if (type == 0) {
                    reply.data += payload.toString()
                }
                if (((type == 0 || type == 1) && (flags & END_STREAM)) || type == 3 || type == 7) {
                    finish()
                }
            }
        })
        socket.on('error', finish)
    })
}

const GATEWAYS: string[] = ['/cgi-bin/cgiProgram']
if (process.platform != 'win32') {
    GATEWAYS.push('/fast-bin/fastProgram')
}
//  Larger than LimitRequestForm and within the initial flow control window
const LARGE = 60000
const FRAME = 16384

await withServer('h2-declared-length', PORT, [
    `LimitRequestForm 16K`,
    `ScriptAlias /cgi-bin/ "${TESTDIR}/cgi-bin/" cgiHandler`,
    `<if FAST_MODULE>`,
    `<Route ^/fast-bin/(.*)$>`,
    `    AddHandler fastHandler`,
    `    Prefix /fast-bin`,
    `    Documents ${TESTDIR}/fast-bin`,
    `    FastConnect 127.0.0.1:0 launch keep min=1 max=1 maxRequests=unlimited timeout=5mins multiplex=1 wait=60secs`,
    `    Target run $1`,
    `</Route>`,
    `</if>`,
    `<Route ^/put/>`,
    `    Prefix /put`,
    `    Documents ${PUTDIR}`,
    `    Methods set GET PUT`,
    `</Route>`,
], async () => {
    mkdirSync(PUTDIR, {recursive: true})
    for (let path of GATEWAYS) {
        //  A declared body above LimitRequestForm is streamed to the gateway, as it is over HTTP/1
        let reply = await send('POST', path, [['content-type', 'application/octet-stream'],
            ['content-length', String(LARGE)]], Buffer.alloc(LARGE, 'a'))
        ttrue(reply.status == 200, `${path}: declared HTTP/2 body is accepted, got ${reply.status}`)
        ttrue(reply.data.includes(`CONTENT_LENGTH=${LARGE}`), `${path}: CONTENT_LENGTH is the declared length`)
    }

    //  A complete HTTP/2 PUT replaces the file
    let plain = resolve(PUTDIR, 'plain.txt')
    writeFileSync(plain, 'ORIGINAL')
    let reply = await send('PUT', '/put/plain.txt', [['content-length', '7']], Buffer.from('NEWBODY'))
    ttrue(reply.status == 204 || reply.status == 200, `plain PUT succeeds, got ${reply.status}`)
    ttrue(readFileSync(plain, 'utf8') == 'NEWBODY', 'plain PUT wrote the body')

    //  A ranged PUT whose body is shorter than its Content-Range is refused before anything is written
    let target = resolve(PUTDIR, 'target.txt')
    writeFileSync(target, '0123456789ABCDEFGHIJ')
    reply = await send('PUT', '/put/target.txt', [['content-range', 'bytes 0-9/20'], ['content-length', '5']],
        Buffer.from('YYYYY'))
    ttrue(reply.status == 400, `short ranged PUT is refused, got ${reply.status}`)
    ttrue(readFileSync(target, 'utf8') == '0123456789ABCDEFGHIJ', 'short ranged PUT left the file untouched')

    //  A ranged PUT whose body matches its Content-Range updates in place
    reply = await send('PUT', '/put/target.txt', [['content-range', 'bytes 0-4/20'], ['content-length', '5']],
        Buffer.from('YYYYY'))
    ttrue(reply.status == 204 || reply.status == 200, `exact ranged PUT succeeds, got ${reply.status}`)
    ttrue(readFileSync(target, 'utf8') == 'YYYYY56789ABCDEFGHIJ', 'exact ranged PUT wrote the range')
})
