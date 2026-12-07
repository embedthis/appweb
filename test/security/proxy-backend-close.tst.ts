/*
    proxy-backend-close.tst.ts - A backend that closes its connection ends the proxied response, it does not hang it
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import net from 'node:net'
import {resolve} from 'node:path'
import {HAS_PROXY, NO_PROXY} from '../utils/gateways'
import {TESTDIR, removeDir, spawnServer, waitForServer, workDir} from './server'

const PORT = 4721
const BACKPORT = 4576

if (!HAS_PROXY) {
    console.log(`SKIP: ${NO_PROXY}`)
    process.exit(0)
}

//  Backend: /http10 answers HTTP/1.0 with a close-delimited body, /short declares 100 bytes and sends 10, then closes
const backend = net.createServer(sock => {
    let data = ''
    sock.on('data', chunk => {
        data += chunk.toString()
        if (!data.includes('\r\n\r\n')) return
        if (data.startsWith('GET /http10')) {
            sock.end('HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\n\r\n' + 'C'.repeat(20))
        } else {
            sock.write('HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n0123456789')
            setTimeout(() => sock.destroy(), 200)
        }
    })
})
await new Promise<void>(done => backend.listen(BACKPORT, '127.0.0.1', done))

let work = workDir('proxy-backend-close')
rmSync(work, {recursive: true, force: true})
mkdirSync(resolve(work, 'web'), {recursive: true})
writeFileSync(resolve(work, 'web/index.html'), 'front')
writeFileSync(resolve(work, 'appweb.conf'), [
    `Listen 127.0.0.1:${PORT}`,
    `Documents ${work}/web`,
    `InactivityTimeout 30secs`,
    `<Route ^/proxy/(.*)$>`,
    `    Reset pipeline`,
    `    SetHandler proxyHandler`,
    `    Prefix /proxy`,
    `    ProxyConnect 127.0.0.1:${BACKPORT} multiplex=unlimited min=0 max=1`,
    `</Route>`,
    ``,
].join('\n'))

//  Raw request; resolve with the bytes read and whether the server closed within 3 seconds
function raw(path: string): Promise<{data: string, closed: boolean}> {
    return new Promise(done => {
        let data = ''
        let sock = net.connect(PORT, '127.0.0.1', () => sock.write(`GET ${path} HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n`))
        let timer = setTimeout(() => { sock.destroy(); done({data, closed: false}) }, 3000)
        sock.on('data', d => { data += d.toString() })
        sock.on('close', () => { clearTimeout(timer); done({data, closed: true}) })
        sock.on('error', () => {})
    })
}

let server = spawnServer(['--config', resolve(work, 'appweb.conf')], {cwd: work})
try {
    ttrue(await waitForServer(PORT), 'server must start')

    let r = await raw('/proxy/http10')
    ttrue(r.data.startsWith('HTTP/1.1 200'), 'an HTTP/1.0 backend response is relayed')
    ttrue(r.data.includes('C'.repeat(20)) && r.data.endsWith('0\r\n\r\n'),
        'the close-delimited body is complete and the chunked framing is terminated: ' + JSON.stringify(r.data.slice(-40)))

    r = await raw('/proxy/short')
    ttrue(r.closed, 'a body truncated below its Content-Length must end the client connection, not hang it')
    ttrue(!r.data.endsWith('0\r\n\r\n'), 'a truncated body must not be presented as a complete response')
} finally {
    server.kill('SIGKILL')
    backend.close()
    await removeDir(work, server.exited)
}
