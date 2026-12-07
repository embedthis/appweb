/*
    tls-abort-download.tst.ts - A TLS client that abandons a large download must not crash the server

    A write failure while the file handler puts a read window downstream completes the request and closes the
    document from within that write. The handler must not read the next window from the closed file. Abandoned
    downloads over TLS reach this every few requests.
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {connect} from 'node:tls'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, waitForPortFree, workDir} from './server'

const PORT = 4557
const ROUNDS = 100
const CERTS = resolve(TESTDIR, '../certs')
const work = workDir('tls-abort-download')

//  Request the document, read the first bytes, then drop the connection
function abandon(): Promise<void> {
    return new Promise(done => {
        let received = 0
        let sock = connect({host: '127.0.0.1', port: PORT, rejectUnauthorized: false}, () => {
            sock.write('GET /big.txt HTTP/1.1\r\nHost: localhost\r\n\r\n')
        })
        sock.on('data', (chunk: Buffer) => {
            received += chunk.length
            if (received >= 4096) {
                sock.destroy()
            }
        })
        sock.on('error', () => {})
        sock.on('close', () => done())
        setTimeout(() => sock.destroy(), 5000)
    })
}

function served(): Promise<boolean> {
    return new Promise(done => {
        let text = ''
        let sock = connect({host: '127.0.0.1', port: PORT, rejectUnauthorized: false}, () => {
            sock.write('GET /index.html HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n')
        })
        sock.on('data', (chunk: Buffer) => { text += chunk.toString() })
        sock.on('error', () => done(false))
        sock.on('close', () => done(/^HTTP\/1\.1 200/.test(text)))
        setTimeout(() => sock.destroy(), 5000)
    })
}

rmSync(work, {recursive: true, force: true})
mkdirSync(resolve(work, 'web'), {recursive: true})
writeFileSync(resolve(work, 'web/big.txt'), 'b'.repeat(1024 * 1024))
writeFileSync(resolve(work, 'web/index.html'), 'alive\n')
writeFileSync(resolve(work, 'appweb.conf'), [
    `ErrorLog ${work}/error.log level=1`,
    `ListenSecure 127.0.0.1:${PORT}`,
    `Documents ${work}/web`,
    `AddHandler fileHandler`,
    `SSLCertificateFile ${CERTS}/test.crt`,
    `SSLCertificateKeyFile ${CERTS}/test.key`,
    ``,
].join('\n'))

ttrue(await waitForPortFree(PORT))
let server = spawnServer(['--config', resolve(work, 'appweb.conf')])
try {
    let up = false
    for (let i = 0; i < 40 && !up; i++) {
        up = await served()
        if (!up) {
            await Bun.sleep(250)
        }
    }
    ttrue(up, 'the TLS server must start')
    for (let i = 0; i < ROUNDS; i++) {
        await Promise.all([abandon(), abandon(), abandon(), abandon()])
    }
    ttrue(await served(), `the server must still answer after ${ROUNDS * 4} abandoned TLS downloads`)
} finally {
    server.kill('SIGKILL')
    await removeDir(work, server.exited)
}
