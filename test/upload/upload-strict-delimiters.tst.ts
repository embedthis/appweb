/*
    upload-strict-delimiters.tst.ts - The upload filter splits a multipart body where a strict RFC 2046 parser does
 */

import {teq, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readdirSync, readFileSync, rmSync} from 'node:fs'
import net from 'node:net'
import {resolve} from 'node:path'
import {BIN, withServer, workDir} from '../security/server'

const PORT = 7284
const B = 'strict-delimiters'

function request(port: number, body: Buffer, timeout = 10000): Promise<string> {
    return new Promise(resolvePromise => {
        let socket = net.connect(port, '127.0.0.1')
        let text = ''
        let timer = setTimeout(() => socket.destroy(), timeout)
        socket.on('connect', () => {
            socket.write(Buffer.concat([Buffer.from([
                'POST /up/index.html HTTP/1.1',
                `Host: 127.0.0.1:${port}`,
                `Content-Type: multipart/form-data; boundary=${B}`,
                `Content-Length: ${body.length}`,
                'Connection: close',
                '', '',
            ].join('\r\n')), body]))
        })
        socket.on('data', data => (text += data.toString('latin1')))
        socket.on('error', () => {})
        socket.on('close', () => {
            clearTimeout(timer)
            resolvePromise(text)
        })
    })
}

function status(response: string): string {
    return response.split('\r\n')[0]
}

function part(headers: string, data: string): string {
    return `--${B}\r\n${headers}\r\n\r\n${data}\r\n`
}

function body(parts: string[], close = `--${B}--\r\n`): Buffer {
    return Buffer.from(parts.join('') + close, 'latin1')
}

if (!existsSync(BIN)) {
    console.log('appweb binary not built, skipping')
    process.exit(0)
}

let uploads = resolve(workDir('upload-strict-delimiters'), 'uploads')

function staged(): string[] {
    let files = existsSync(uploads) ? readdirSync(uploads) : []
    for (let file of files) {
        rmSync(resolve(uploads, file))
    }
    return files
}

await withServer('upload-strict-delimiters', PORT, [
    '<Route ^/up/>',
    '    Prefix /up',
    '    AddFilter uploadFilter',
    `    UploadDir ${uploads}`,
    '    UploadAutoDelete off',
    '    SetHandler fileHandler',
    '</Route>',
], async () => {
    mkdirSync(uploads, {recursive: true})
    let smuggled = 'Content-Disposition: form-data; name="f"; filename="smuggled.txt"\r\n\r\nPAYLOAD'

    //  Control: a text field and a file part
    let reply = await request(PORT, body([
        part('Content-Disposition: form-data; name="t"', 'TEXT'),
        part('Content-Disposition: form-data; name="f"; filename="ok.txt"', 'FILE'),
    ]))
    teq(status(reply), 'HTTP/1.1 200 OK')
    teq(staged().length, 1)

    //  A line that only begins with the boundary is content of the text field, not a delimiter
    reply = await request(PORT, body([
        part('Content-Disposition: form-data; name="t"', `TEXT\r\n--${B}abc\r\n${smuggled}`),
    ]))
    teq(status(reply), 'HTTP/1.1 200 OK')
    teq(staged().length, 0)

    //  A boundary that does not start a line is file content
    reply = await request(PORT, body([
        part('Content-Disposition: form-data; name="f"; filename="ok.txt"', `FILEzz--${B}\r\n${smuggled}`),
    ]))
    teq(status(reply), 'HTTP/1.1 200 OK')
    let files = existsSync(uploads) ? readdirSync(uploads) : []
    teq(files.length, 1)
    if (files.length == 1) {
        teq(readFileSync(resolve(uploads, files[0]), 'latin1'), `FILEzz--${B}\r\n${smuggled}`)
    }
    staged()

    //  A second Content-Disposition in one part is refused rather than replacing the first
    reply = await request(PORT, body([
        part('Content-Disposition: form-data; name="t"\r\nContent-Disposition: form-data; name="f"; filename="dup.txt"',
            'PAYLOAD'),
    ]))
    teq(status(reply), 'HTTP/1.1 400 Bad Request')
    teq(staged().length, 0)

    //  Transport padding after the boundary and after the closing delimiter is permitted by RFC 2046
    reply = await request(PORT, body([
        `--${B}  \r\nContent-Disposition: form-data; name="f"; filename="ok.txt"\r\n\r\nFILE\r\n`,
    ], `--${B}-- \t\r\n`))
    teq(status(reply), 'HTTP/1.1 200 OK')
    teq(staged().length, 1)
})
