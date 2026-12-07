/*
    config-include-glob.tst.ts - An Include glob that matches no file must stop startup
 */

import {tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

const PORT = 4692

function configure(name: string, lines: string[]): {work: string, conf: string} {
    let work = workDir(name)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(resolve(work, 'present'), {recursive: true})
    writeFileSync(resolve(work, 'present/a.conf'), 'Header set X-Included a\n')
    let conf = resolve(work, 'appweb.conf')
    writeFileSync(conf, [
        `ErrorLog ${work}/error.log level=4`,
        `Listen 127.0.0.1:${PORT}`,
        `Documents ${TESTDIR}/web`,
        `AddHandler fileHandler html txt ""`,
        ...lines,
        '',
    ].join('\n'))
    return {work, conf}
}

async function expectRefused(name: string, lines: string[], message: string): Promise<void> {
    let {work, conf} = configure(name, lines)
    let server = spawnServer(['--config', conf], {stdout: 'pipe'})
    let exited = await Promise.race([server.exited, Bun.sleep(5000).then(() => 'timeout')])
    if (exited == 'timeout') {
        server.kill('SIGKILL')
        await server.exited
    }
    ttrue(exited != 'timeout', `${name}: the server started with an Include that matches nothing`)
    ttrue(typeof exited == 'number' && exited != 0)
    let output = await new Response(server.stderr).text()
    let log = resolve(work, 'error.log')
    if (existsSync(log)) {
        output += readFileSync(log, 'utf8')
    }
    ttrue(output.includes(message), `${name}: expected "${message}" but got:\n${output}`)
    await removeDir(work, server.exited)
    ttrue(await waitForPortFree(PORT))
}

//  Start the server and return the X-Included header of a response, or null if absent
async function expectStarted(name: string, lines: string[]): Promise<string | null> {
    let {work, conf} = configure(name, lines)
    let server = spawnServer(['--config', conf])
    try {
        ttrue(await waitForServer(PORT), `${name}: the server must start`)
        let response = await fetch(`http://127.0.0.1:${PORT}/index.html`)
        return response.headers.get('x-included')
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

    await expectRefused('include-glob-missing', ['Include missing/*.conf'], 'matches no file')
    await expectRefused('include-glob-no-match', ['Include present/*.nomatch'], 'matches no file')
    await expectRefused('include-file-missing', ['Include missing.conf'], 'Cannot open')

    ttrue(await expectStarted('include-glob-match', ['Include present/*.conf']) == 'a')
    ttrue(await expectStarted('include-optional-missing', ['IncludeOptional missing/*.conf']) == null)
    ttrue(await expectStarted('include-optional-file-missing', ['IncludeOptional missing.conf']) == null)
    ttrue(await expectStarted('include-optional-match', ['IncludeOptional present/*.conf']) == 'a')
}
