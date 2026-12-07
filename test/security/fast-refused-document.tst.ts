/*
    fast-refused-document.tst.ts - A FastCGI request whose document the server refused never reaches the app

    The server refuses a document that is sensitive (.git, .env, backups) or a symbolic link. The client is told
    404 and the FastCGI app must not be sent BEGIN_REQUEST, PARAMS or the request body for it.

    The app here is a FastCGI responder on a Bun socket that counts the requests it is handed.
 */

import {tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, symlinkSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, withServer, workDir} from './server'

const NAME = 'fast-refused-document'
const PORT = 4640
const APP_PORT = 4641

let begun = 0
let bodies: string[] = []

function record(type: number, id: number, content: Buffer): Buffer {
    let header = Buffer.from([1, type, id >> 8, id & 0xff, content.length >> 8, content.length & 0xff, 0, 0])
    return Buffer.concat([header, content])
}

//  Minimal FastCGI responder: answer each request once its STDIN ends
let app = Bun.listen({
    hostname: '127.0.0.1',
    port: APP_PORT,
    socket: {
        open(socket: any) {
            socket.data = {buf: Buffer.alloc(0), stdin: ''}
        },
        data(socket: any, data: Buffer) {
            let state = socket.data
            state.buf = Buffer.concat([state.buf, data])
            while (state.buf.length >= 8) {
                let type = state.buf[1], id = (state.buf[2] << 8) | state.buf[3]
                let len = (state.buf[4] << 8) | state.buf[5], pad = state.buf[6]
                if (state.buf.length < 8 + len + pad) {
                    break
                }
                let content = state.buf.subarray(8, 8 + len)
                state.buf = state.buf.subarray(8 + len + pad)
                if (type == 1) {
                    begun++
                } else if (type == 5 && len > 0) {
                    state.stdin += content.toString('latin1')
                } else if (type == 5) {
                    bodies.push(state.stdin)
                    socket.write(Buffer.concat([
                        record(6, id, Buffer.from('Status: 200\r\nContent-Type: text/plain\r\n\r\nFAST-APP-RAN')),
                        record(6, id, Buffer.alloc(0)),
                        record(3, id, Buffer.alloc(8)),
                    ]))
                    socket.end()
                }
            }
        },
    },
})

async function post(path: string): Promise<number> {
    let response = await fetch(`http://127.0.0.1:${PORT}${path}`, {method: 'POST', body: 'action=delete&id=7',
        headers: {'Content-Type': 'application/x-www-form-urlencoded'}})
    await response.text()
    return response.status
}

try {
    if (!existsSync(BIN)) {
        tskip(`appweb is not built at ${BIN}`)
    } else {
        let docs = resolve(workDir(NAME), 'fdocs')
        await withServer(NAME, PORT, [
            '<Route ^/f/(.*)$>',
            '    Prefix /f',
            `    Documents ${docs}`,
            '    AddHandler fastHandler fcgi',
            `    FastConnect 127.0.0.1:${APP_PORT}`,
            '    Target run $1',
            '</Route>',
        ], async () => {
            mkdirSync(resolve(docs, '.git'), {recursive: true})
            writeFileSync(resolve(docs, 'a.fcgi'), 'x')
            writeFileSync(resolve(docs, '.git/a.fcgi'), 'x')
            if (process.platform != 'win32') {
                symlinkSync('/etc/hosts', resolve(docs, 'link.fcgi'))
            }
            //  Control: an ordinary document reaches the app with its body
            ttrue(await post('/f/a.fcgi') == 200)
            ttrue(begun == 1 && bodies[0] == 'action=delete&id=7')

            //  Refused documents: the client is told 404 and the app must not be handed the request
            let refused = ['/f/.git/a.fcgi']
            if (process.platform != 'win32') {
                refused.push('/f/link.fcgi')
            }
            for (let path of refused) {
                let before = begun
                let status = await post(path)
                if (begun != before) {
                    console.log(`${path} answered ${status} but the FastCGI app was handed the request`)
                }
                ttrue(status == 404)
                ttrue(begun == before)
            }
        })
    }
} finally {
    app.stop(true)
}
