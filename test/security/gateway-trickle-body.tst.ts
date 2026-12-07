/*
    gateway-trickle-body.tst.ts - A client that trickles a request body must not hold a FastCGI app or a CGI process
 */

import {tskip, ttrue} from '@embedthis/testme'
import {Config} from '@embedthis/ejscript'
import {existsSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, withServer} from './server'

if (Config.OS == 'windows') {
    tskip('FastCGI is not built on Windows')
    process.exit(0)
}
const FAST = resolve(TESTDIR, '../build/bin/fastProgram')
const CGI = resolve(TESTDIR, '../build/bin/cgiProgram')
if (!existsSync(FAST) || !existsSync(CGI)) {
    tskip('CGI and FastCGI test programs are not built')
    process.exit(0)
}
const FAST_PORT = 4712
const CGI_PORT = 4713

/*
    Open a connection that sends the start of a POST and then stops. The returned closer ends it.
 */
async function trickle(port: number, path: string): Promise<() => void> {
    let header = `POST ${path} HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 1000\r\n` +
        `Content-Type: application/octet-stream\r\n\r\nAAAAAAAAAA`
    let socket = await Bun.connect({
        hostname: '127.0.0.1', port,
        socket: {data() {}, open(s) { s.write(header) }, error() {}, close() {}},
    })
    await Bun.sleep(300)
    return () => socket.end()
}

async function timed(url: string): Promise<{status: number, elapsed: number, body: string}> {
    let start = Date.now()
    let body = ''
    let status = await fetch(url, {signal: AbortSignal.timeout(15000)}).then(async r => {
        body = await r.text()
        return r.status
    }).catch(() => 0)
    return {status, elapsed: Date.now() - start, body}
}

await withServer('gateway-held-body-fast', FAST_PORT, [
    `LimitRequestForm 64K`,
    `<Route ^/fast-bin/(.*)$>`,
    `    Prefix /fast-bin`,
    `    Documents ${TESTDIR}/../build/bin`,
    `    SetHandler fastHandler`,
    `    FastConnect 127.0.0.1:0 launch max=1 multiplex=1 wait=3secs keep=false`,
    `    Target run $1`,
    `</Route>`,
    `<Route ^/fast-upload/(.*)$>`,
    `    Prefix /fast-upload`,
    `    Documents ${TESTDIR}/../build/bin`,
    `    SetHandler fastHandler`,
    `    AddFilter uploadFilter`,
    `    UploadDir ${TESTDIR}/tmp`,
    `    FastConnect 127.0.0.1:0 launch max=1 multiplex=1 wait=3secs keep=false`,
    `    Target run $1`,
    `</Route>`,
], async () => {
    let base = `http://127.0.0.1:${FAST_PORT}`
    //  Warm the app so the launch does not count against the timing
    ttrue((await timed(base + '/fast-bin/fastProgram')).status == 200)

    let close = await trickle(FAST_PORT, '/fast-bin/fastProgram')
    try {
        let r = await timed(base + '/fast-bin/fastProgram')
        if (r.status != 200) {
            console.log(`a trickling POST held the only FastCGI app: ${r.status} after ${r.elapsed} ms`)
        }
        ttrue(r.status == 200)
        ttrue(r.elapsed < 2000)
    } finally {
        close()
    }
    //  A multipart body is rewritten to a form: the app must be told the length and type of what it receives
    let form = new FormData()
    form.append('t', 'hello')
    form.append('f', new Blob(['hello file']), 'up.txt')
    let response = await fetch(base + '/fast-upload/fastProgram?SWITCHES=-e', {method: 'POST', body: form})
    let body = await response.text()
    ttrue(response.status == 200)
    if (!body.includes('CONTENT_LENGTH=7') || !body.includes('CONTENT_TYPE=application/x-www-form-urlencoded')) {
        console.log(body)
    }
    ttrue(body.includes('CONTENT_LENGTH=7'))
    ttrue(body.includes('CONTENT_TYPE=application/x-www-form-urlencoded'))
})

await withServer('gateway-held-body-cgi', CGI_PORT, [
    `LimitRequestForm 64K`,
    `LimitProcesses 1`,
    `AddHandler cgiHandler cgi`,
    `ScriptAlias /cgi-bin/ "${TESTDIR}/../build/bin/" cgiHandler`,
], async () => {
    let base = `http://127.0.0.1:${CGI_PORT}`
    ttrue((await timed(base + '/cgi-bin/cgiProgram')).status == 200)

    let close = await trickle(CGI_PORT, '/cgi-bin/cgiProgram')
    try {
        let r = await timed(base + '/cgi-bin/cgiProgram')
        if (r.status != 200) {
            console.log(`a trickling POST held the only CGI process slot: ${r.status} after ${r.elapsed} ms`)
        }
        ttrue(r.status == 200)
    } finally {
        close()
    }
})
