/*
    missing-script.tst.ts - A request for a CGI script that is absent or not executable is answered 404 without
    writing an error log record

    The error log is written for every unauthenticated request otherwise, so a flood of requests for missing scripts
    would rotate out the records an operator needs.
 */

import {teq, tskip, ttrue} from '@embedthis/testme'
import {chmodSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, spawnServer, waitForServer} from '../security/server'

if (process.platform == 'win32') {
    tskip('Skip test -- the CGI scripts are POSIX shell scripts and Windows has no execute permission')
    process.exit(0)
}

const PORT = 4708
const WORK = resolve(TESTDIR, 'tmp/cgi-missing-script')
const COUNT = 5

async function status(path: string): Promise<{code: number, body: string}> {
    let response = await fetch(`http://127.0.0.1:${PORT}${path}`, {signal: AbortSignal.timeout(20000)})
    return {code: response.status, body: await response.text()}
}

rmSync(WORK, {recursive: true, force: true})
mkdirSync(resolve(WORK, 'docs'), {recursive: true})
writeFileSync(resolve(WORK, 'docs/index.html'), 'index')
writeFileSync(resolve(WORK, 'docs/ok.cgi'), `#!/bin/sh\nprintf 'Content-Type: text/plain\\n\\nran\\n'\n`)
chmodSync(resolve(WORK, 'docs/ok.cgi'), 0o755)
writeFileSync(resolve(WORK, 'docs/plain.cgi'), `#!/bin/sh\nprintf 'Content-Type: text/plain\\n\\nran\\n'\n`)
chmodSync(resolve(WORK, 'docs/plain.cgi'), 0o644)
mkdirSync(resolve(WORK, 'docs/dir.cgi'))
writeFileSync(resolve(WORK, 'appweb.conf'), [
    `ErrorLog ${WORK}/error.log level=2`,
    `Listen 127.0.0.1:${PORT}`,
    `Documents ${WORK}/docs`,
    `AddHandler cgiHandler cgi`,
    ``,
].join('\n'))

let server = spawnServer(['--config', resolve(WORK, 'appweb.conf')], {stderr: 'ignore'})
try {
    ttrue(await waitForServer(PORT))

    let ok = await status('/ok.cgi')
    teq(ok.code, 200)
    ttrue(ok.body.includes('ran'))

    for (let i = 0; i < COUNT; i++) {
        teq((await status(`/nosuch${i}.cgi`)).code, 404, 'a missing script is not found')
    }
    teq((await status('/plain.cgi')).code, 404, 'a script that is not executable is not found')
    teq((await status('/dir.cgi')).code, 404, 'a directory is not a script')

    let log = existsSync(resolve(WORK, 'error.log')) ? readFileSync(resolve(WORK, 'error.log'), 'utf8') : ''
    if (log.includes('nosuch')) {
        console.log(log)
    }
    ttrue(!log.includes('nosuch'), 'requests for missing scripts must not be written to the error log')
    ttrue(!log.includes('Cannot access'), 'the error log must not record a failed program lookup')
} finally {
    server.kill('SIGKILL')
    await server.exited
    rmSync(WORK, {recursive: true, force: true})
}
