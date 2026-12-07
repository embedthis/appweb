/*
    backend-acquire-wait.tst.ts - A request waiting for a FastCGI or proxy backend app does not hold a worker thread
 */

import {tskip, ttrue} from '@embedthis/testme'
import {Config} from '@embedthis/ejscript'
import {existsSync, mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, waitForPortFree, withServer, workDir} from './server'

if (Config.OS == 'windows') {
    tskip('the proxy handler and FastCGI fixtures are not built on Windows')
    process.exit(0)
}
if (!existsSync(resolve(TESTDIR, '../build/bin/fastProgram'))) {
    tskip('FastCGI is not built')
    process.exit(0)
}

const HOLD = 3000
const WAITERS = 5
//  A static request must not queue behind the waiting requests
const STATIC_LIMIT = 1000

async function timed(url: string): Promise<{status: number, elapsed: number}> {
    let start = Date.now()
    let status = await fetch(url, {signal: AbortSignal.timeout(30000)}).then(async r => {
        await r.arrayBuffer()
        return r.status
    }).catch(() => 0)
    return {status, elapsed: Date.now() - start}
}

/*
    Hold the app with one slow request, queue WAITERS more, and check that a static request is still answered promptly.
    "expected" is the status every waiter must get.
 */
async function scenario(name: string, base: string, slow: string, quick: string, expected: number) {
    let holder = timed(base + slow)
    await Bun.sleep(300)
    let waiters = Array.from({length: WAITERS}, () => timed(base + quick))
    await Bun.sleep(300)
    let page = await timed(`${base}/index.html`)
    let results = await Promise.all(waiters)
    let held = await holder
    console.log(`${name}: static ${page.status} in ${page.elapsed}ms, holder ${held.status}, waiters ` +
        results.map(r => `${r.status} in ${r.elapsed}ms`).join(', '))
    ttrue(page.status == 200, `${name}: static request answers`)
    ttrue(page.elapsed < STATIC_LIMIT, `${name}: static request is not held behind the waiting requests`)
    ttrue(held.status == 200, `${name}: the request holding the app completes`)
    for (let r of results) {
        ttrue(r.status == expected, `${name}: waiter answered ${r.status}, expected ${expected}`)
    }
}

/*
    Requests that arrive with a body while they wait must still deliver all of it: a sized body, a body of undeclared
    length that the gateway holds until complete, and a small one.
 */
async function bodyScenario(name: string, base: string, slow: string, quick: string, received: (text: string) => number) {
    let holder = timed(base + slow)
    await Bun.sleep(300)
    let sizes = [300 * 1024, 100 * 1024, 20]
    let chunked = (size: number) => new ReadableStream({
        start(controller) {
            controller.enqueue(new Uint8Array(size).fill(65))
            controller.close()
        },
    })
    let posts = sizes.map(async (size, i) => {
        let init: any = i == 1 ? {method: 'POST', body: chunked(size), duplex: 'half'} :
            {method: 'POST', body: 'A'.repeat(size)}
        let response = await fetch(base + quick, {...init, signal: AbortSignal.timeout(30000)})
        return {status: response.status, size, got: received(await response.text())}
    })
    let results = await Promise.all(posts)
    await holder
    for (let r of results) {
        ttrue(r.status == 200, `${name}: POST of ${r.size} answered ${r.status}`)
        ttrue(r.got == r.size, `${name}: POST of ${r.size} delivered ${r.got} bytes`)
    }
}

const fastRoute = (wait: string) => [
    '<Route ^/fast-bin/(.*)$>',
    '    AddHandler fastHandler',
    '    Prefix /fast-bin',
    `    Documents ${TESTDIR}/fast-bin`,
    `    FastConnect 127.0.0.1:0 launch keep min=0 max=1 multiplex=1 wait=${wait}`,
    '    Target run $1',
    '</Route>',
]
const fastSlow = `/fast-bin/fastProgram?SWITCHES=-d%20${HOLD / 1000}`
const fastQuick = '/fast-bin/fastProgram'

await withServer('acquire-wait-fast', 4693, fastRoute('8secs'), async () => {
    await scenario('FastCGI', 'http://127.0.0.1:4693', fastSlow, fastQuick, 200)
})
await withServer('acquire-wait-fast-body', 4698, fastRoute('8secs'), async () => {
    await bodyScenario('FastCGI body', 'http://127.0.0.1:4698', fastSlow, fastQuick,
        text => parseInt(text.match(/Post Data ([0-9]+) bytes/)?.[1] || '-1'))
})
await withServer('acquire-wait-fast-timeout', 4694, fastRoute('1sec'), async () => {
    await scenario('FastCGI wait expires', 'http://127.0.0.1:4694', fastSlow, fastQuick, 503)
})

//  A proxy backend whose /slow answers after HOLD
const BACKEND = 4695
const WORK = workDir('acquire-wait-backend')
rmSync(WORK, {recursive: true, force: true})
mkdirSync(WORK, {recursive: true})
writeFileSync(resolve(WORK, 'backend.ts'), [
    `Bun.serve({hostname: '127.0.0.1', port: ${BACKEND}, async fetch(req) {`,
    `    if (new URL(req.url).pathname.endsWith('/slow')) { await Bun.sleep(${HOLD}) }`,
    `    return new Response('received ' + (await req.arrayBuffer()).byteLength + ' bytes')`,
    `}})`,
    ``,
].join('\n'))
ttrue(await waitForPortFree(BACKEND))
let bun = Bun.spawn([process.execPath, resolve(WORK, 'backend.ts')], {stdout: 'ignore', stderr: 'ignore'})
process.on('exit', () => bun.kill('SIGKILL'))
for (let i = 0; i < 40; i++) {
    if (await fetch(`http://127.0.0.1:${BACKEND}/x`).then(() => true).catch(() => false)) {
        break
    }
    await Bun.sleep(100)
}

const proxyRoute = (wait: string) => [
    '<Route ^/proxy/(.*)$>',
    '    Reset pipeline',
    '    SetHandler proxyHandler',
    '    Prefix /proxy',
    `    ProxyConnect 127.0.0.1:${BACKEND} min=0 max=1 multiplex=1 wait=${wait}`,
    '</Route>',
]
try {
    await withServer('acquire-wait-proxy', 4696, proxyRoute('8secs'), async () => {
        await scenario('Proxy', 'http://127.0.0.1:4696', '/proxy/slow', '/proxy/quick', 200)
    })
    await withServer('acquire-wait-proxy-body', 4699, proxyRoute('8secs'), async () => {
        await bodyScenario('Proxy body', 'http://127.0.0.1:4699', '/proxy/slow', '/proxy/quick',
            text => parseInt(text.match(/received ([0-9]+) bytes/)?.[1] || '-1'))
    })
    await withServer('acquire-wait-proxy-timeout', 4697, proxyRoute('1sec'), async () => {
        await scenario('Proxy wait expires', 'http://127.0.0.1:4697', '/proxy/slow', '/proxy/quick', 503)
    })
} finally {
    bun.kill('SIGKILL')
    await bun.exited
    await removeDir(WORK)
}
