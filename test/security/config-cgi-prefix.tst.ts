/*
    config-cgi-prefix.tst.ts - A CgiPrefix that lets request parameters forge server variables must stop startup
 */

import {tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

const PORT = 4711

function configure(name: string, prefix: string): {work: string, conf: string} {
    let work = workDir(name)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    let conf = resolve(work, 'appweb.conf')
    writeFileSync(conf, [
        `ErrorLog ${work}/error.log level=4`,
        `Listen 127.0.0.1:${PORT}`,
        `Documents ${TESTDIR}/web`,
        `AddHandler fileHandler html txt ""`,
        `CgiPrefix ${prefix}`,
        '',
    ].join('\n'))
    return {work, conf}
}

async function expectRefused(name: string, prefix: string): Promise<void> {
    let {work, conf} = configure(name, prefix)
    let server = spawnServer(['--config', conf], {stdout: 'pipe'})
    let exited = await Promise.race([server.exited, Bun.sleep(5000).then(() => 'timeout')])
    if (exited == 'timeout') {
        server.kill('SIGKILL')
        await server.exited
    }
    ttrue(exited != 'timeout', `${name}: the server started with CgiPrefix ${prefix}`)
    ttrue(typeof exited == 'number' && exited != 0)
    let output = await new Response(server.stderr).text()
    let log = resolve(work, 'error.log')
    if (existsSync(log)) {
        output += readFileSync(log, 'utf8')
    }
    ttrue(output.includes('CgiPrefix'), `${name}: expected a CgiPrefix diagnostic but got:\n${output}`)
    await removeDir(work, server.exited)
    ttrue(await waitForPortFree(PORT))
}

async function expectStarted(name: string, prefix: string): Promise<void> {
    let {work, conf} = configure(name, prefix)
    let server = spawnServer(['--config', conf])
    try {
        ttrue(await waitForServer(PORT), `${name}: the server must start with CgiPrefix ${prefix}`)
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
        ttrue(await waitForPortFree(PORT))
    }
}

if (!existsSync(BIN)) {
    tskip(`Skip test -- appweb is not built at ${BIN}`)
} else {
    ttrue(await waitForPortFree(PORT))

    await expectRefused('cgi-prefix-empty', '""')
    await expectRefused('cgi-prefix-http', 'HTTP_')
    await expectRefused('cgi-prefix-http-lower', 'http_X')
    await expectRefused('cgi-prefix-reserved', 'PHPRC')

    await expectStarted('cgi-prefix-valid', 'CGI_')
}
