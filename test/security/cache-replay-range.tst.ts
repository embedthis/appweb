/*
    cache-replay-range.tst.ts - A Range request served from the server response cache is framed as what is sent
 */

import {teq, ttrue} from '@embedthis/testme'
import {mkdirSync, writeFileSync} from 'node:fs'
import net from 'node:net'
import {resolve} from 'node:path'
import {withServer, workDir} from './server'
import {exchange, status} from './wire'

const PORT = 4570
const NAME = 'cache-replay-range'
const CONTENT = 'hello world 0123456789\n'

function parse(text: string) {
    let end = text.indexOf('\r\n\r\n')
    let head = text.slice(0, end)
    let get = (name: string) => {
        let m = new RegExp(`\r\n${name}: ([^\r]*)`, 'i').exec(head)
        return m ? m[1] : ''
    }
    return {status: head.split('\r\n')[0], length: get('Content-Length'), range: get('Content-Range'),
            etag: get('ETag'), body: text.slice(end + 4)}
}

async function get(headers: string, close = true) {
    let reply = await exchange(PORT, `GET /cached/c.txt HTTP/1.1\r\nHost: 127.0.0.1\r\n${headers}` +
        (close ? 'Connection: close\r\n' : '') + '\r\n', 3000)
    return parse(reply.text)
}

let docs = resolve(workDir(NAME), 'docs')

await withServer(NAME, PORT, [`Documents ${docs}`, '<Route ^/cached/>', '    Cache server=1hour', '</Route>'],
    async () => {
    mkdirSync(resolve(docs, 'cached'), {recursive: true})
    writeFileSync(resolve(docs, 'cached', 'c.txt'), CONTENT)

    //  First request is served by the file handler and captured; the second is replayed from the cache
    let first = await get('')
    teq(first.body, CONTENT)
    let replay = await get('')
    teq(replay.body, CONTENT)
    ttrue(replay.etag != first.etag)

    //  A range of the replay: status, Content-Range and Content-Length describe the bytes actually sent
    let r = await get('Range: bytes=0-4\r\n')
    ttrue(r.status.includes('206'))
    teq(r.body, 'hello')
    teq(r.range, `bytes 0-4/${CONTENT.length}`)
    teq(r.length, '5')

    let tail = await get('Range: bytes=-5\r\n')
    ttrue(tail.status.includes('206'))
    teq(tail.body, CONTENT.slice(-5))
    teq(tail.range, `bytes ${CONTENT.length - 5}-${CONTENT.length - 1}/${CONTENT.length}`)
    teq(tail.length, '5')

    //  On a keep-alive connection the next response starts where this one's framing says it does. The second
    //  request is sent after the first response arrives, as a connection-pooling proxy sends another user's.
    let text = await new Promise<string>(done => {
        let socket = net.connect(PORT, '127.0.0.1')
        let got = ''
        let sent = false
        let timer = setTimeout(() => { socket.destroy(); done(got) }, 3000)
        socket.on('connect', () => socket.write('GET /cached/c.txt HTTP/1.1\r\nHost: 127.0.0.1\r\nRange: bytes=0-4\r\n\r\n'))
        socket.on('data', chunk => {
            got += chunk.toString('latin1')
            if (!sent && got.includes('\r\n\r\n')) {
                sent = true
                setTimeout(() => socket.write('GET /cached/c.txt HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n'), 100)
            }
        })
        socket.on('close', () => { clearTimeout(timer); done(got) })
        socket.on('error', () => {})
    })
    let one = parse(text)
    ttrue(one.status.includes('206'))
    let consumed = text.indexOf('\r\n\r\n') + 4 + Number(one.length)
    let two = parse(text.slice(consumed))
    ttrue(two.status.startsWith('HTTP/1.1 200'))
    teq(two.body, CONTENT)
})
