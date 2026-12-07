/*
    fast-connect-wildcard.tst.ts - FastConnect with launch and no address must stop startup
 */

import {tskip, ttrue} from '@embedthis/testme'
import {Config} from '@embedthis/ejscript'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

if (Config.OS == 'windows') {
    tskip('FastCGI is not built on Windows')
    process.exit(0)
}
const FAST = resolve(TESTDIR, '../build/bin/fastProgram')
if (!existsSync(FAST)) {
    tskip('FastCGI is not built')
    process.exit(0)
}
const PORT = 4714
const APP_PORT = 4715

function configure(name: string, endpoint: string): {work: string, conf: string} {
    let work = workDir(name)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    let conf = resolve(work, 'appweb.conf')
    writeFileSync(conf, [
        `ErrorLog ${work}/error.log level=4`,
        `Listen 127.0.0.1:${PORT}`,
        `Documents ${TESTDIR}/web`,
        `AddHandler fileHandler html txt ""`,
        `<Route ^/fast/(.*)$>`,
        `    Prefix /fast`,
        `    Documents ${TESTDIR}/../build/bin`,
        `    SetHandler fastHandler`,
        `    FastConnect ${endpoint} launch="${FAST}" max=1`,
        `    Target run $1`,
        `</Route>`,
        '',
    ].join('\n'))
    return {work, conf}
}

async function expectRefused(name: string, endpoint: string): Promise<void> {
    let {work, conf} = configure(name, endpoint)
    let server = spawnServer(['--config', conf], {stdout: 'pipe'})
    let exited = await Promise.race([server.exited, Bun.sleep(5000).then(() => 'timeout')])
    if (exited == 'timeout') {
        server.kill('SIGKILL')
        await server.exited
    }
    ttrue(exited != 'timeout', `${name}: the server started with FastConnect ${endpoint} launch`)
    ttrue(typeof exited == 'number' && exited != 0)
    let output = await new Response(server.stderr).text()
    let log = resolve(work, 'error.log')
    if (existsSync(log)) {
        output += readFileSync(log, 'utf8')
    }
    ttrue(output.includes('FastConnect'), `${name}: expected a FastConnect diagnostic but got:\n${output}`)
    await removeDir(work, server.exited)
    ttrue(await waitForPortFree(PORT))
}

async function expectStarted(name: string, endpoint: string): Promise<void> {
    let {work, conf} = configure(name, endpoint)
    let server = spawnServer(['--config', conf])
    try {
        ttrue(await waitForServer(PORT), `${name}: the server must start with FastConnect ${endpoint} launch`)
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
        ttrue(await waitForPortFree(PORT))
    }
}

await expectRefused('fast-connect-no-address', `:${APP_PORT}`)
await expectRefused('fast-connect-bare-port', `${APP_PORT}`)
await expectRefused('fast-connect-star', `*:${APP_PORT}`)
await expectStarted('fast-connect-loopback', `127.0.0.1:${APP_PORT}`)
await expectStarted('fast-connect-loopback-dynamic', `127.0.0.1`)
