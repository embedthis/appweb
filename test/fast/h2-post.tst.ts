/*
    h2-post.tst.ts - A FastCGI application receives an HTTP/2 request body as it does over HTTP/1

    An HTTP/2 request has no declared body length to fall short of, so the end of its body is not an error.
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, spawnServer, waitForServer} from '../security/server'
import {literal, literalIndexedName, requestBlock, sendH2} from '../security/h2'
import {dechunk} from '../security/raw'
import {exchange} from '../security/wire'

const PORT = 4700
const WORK = resolve(TESTDIR, 'tmp/fast-h2-post')
const PATH = '/fastp/fastProgram?SWITCHES=-e%20-p'
const BODY = 'name=value&other=12345'
const FASTPROGRAM = BIN.replace(/appweb$/, 'fastProgram')

function variable(text: string, name: string): string {
    let match = new RegExp('<P>' + name + '=([^<]*)</P>').exec(text)
    return match ? match[1] : ''
}

rmSync(WORK, {recursive: true, force: true})
mkdirSync(WORK, {recursive: true})
writeFileSync(resolve(WORK, 'appweb.conf'), [
    `ErrorLog ${WORK}/error.log level=2`,
    `Listen 127.0.0.1:${PORT}`,
    `Documents ${TESTDIR}/web`,
    `Http2 on`,
    `Http2Cleartext on`,
    ``,
    `<Route ^/fastp/(.*)$>`,
    `    Reset pipeline`,
    `    SetHandler fastHandler`,
    `    Prefix /fastp`,
    `    Documents ${TESTDIR}/fast-bin`,
    `    FastConnect 127.0.0.1:0 launch="${FASTPROGRAM}" keep min=0 max=1 multiplex=1 wait=60secs`,
    `    Target run $1`,
    `</Route>`,
    ``,
].join('\n'))

let server = spawnServer(['--config', resolve(WORK, 'appweb.conf')], {stderr: 'ignore'})
try {
    ttrue(await waitForServer(PORT))

    let h1 = await exchange(PORT, `POST ${PATH} HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: text/plain\r\n` +
        `Content-Length: ${BODY.length}\r\nConnection: close\r\n\r\n${BODY}`, 30000, '\r\n0\r\n\r\n')
    let text = dechunk(h1.text)
    ttrue(text.startsWith('HTTP/1.1 200'))
    ttrue(variable(text, 'CONTENT_LENGTH') == String(BODY.length))

    //  The same POST over HTTP/2: :method is the static entry 2 given a literal value
    let block = Buffer.concat([
        literalIndexedName(2, 'POST'),
        requestBlock(PATH, `127.0.0.1:${PORT}`, [literal('content-length', String(BODY.length)),
            literal('content-type', 'text/plain')]).subarray(1),
    ])
    let h2 = await sendH2(PORT, block, 30000, Buffer.from(BODY))
    if (variable(h2.data, 'CONTENT_LENGTH') != String(BODY.length)) {
        console.log(h2)
    }
    ttrue(variable(h2.data, 'CONTENT_LENGTH') == String(BODY.length))
    ttrue(h2.data.includes(`Post Data ${BODY.length} bytes found`))

    //  An HTTP/2 POST with no content-length is given the decoded size
    let undeclared = Buffer.concat([
        literalIndexedName(2, 'POST'),
        requestBlock(PATH, `127.0.0.1:${PORT}`, [literal('content-type', 'text/plain')]).subarray(1),
    ])
    let h2Undeclared = await sendH2(PORT, undeclared, 30000, Buffer.from(BODY))
    ttrue(variable(h2Undeclared.data, 'CONTENT_LENGTH') == String(BODY.length))
    ttrue(h2Undeclared.data.includes(`Post Data ${BODY.length} bytes found`))
} finally {
    //  A graceful stop also stops the launched application
    server.kill('SIGTERM')
    await server.exited
    rmSync(WORK, {recursive: true, force: true})
}
