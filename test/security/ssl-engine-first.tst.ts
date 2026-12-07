/*
    ssl-engine-first.tst.ts - SSLEngine ahead of every other SSL directive does not crash the server
 */

import {teq, tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

const PORT = 4683

if (!existsSync(BIN)) {
    tskip(`Skip test -- appweb is not built at ${BIN}`)
} else {
    let work = workDir('ssl-engine-first')
    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    let conf = resolve(work, 'appweb.conf')
    writeFileSync(conf, [
        `ErrorLog ${work}/error.log level=2`,
        `Listen 127.0.0.1:${PORT}`,
        `Documents ${TESTDIR}/web`,
        `AddHandler fileHandler html txt ""`,
        `SSLEngine on`,
        ``,
    ].join('\n'))
    ttrue(await waitForPortFree(PORT))
    let server = spawnServer(['--config', conf])
    try {
        let started = await waitForServer(PORT)
        let log = existsSync(resolve(work, 'error.log')) ? readFileSync(resolve(work, 'error.log'), 'utf8') : ''
        if (log.includes('Unknown directive "SSLEngine"')) {
            tskip('Skip test -- this build has no TLS')
        } else {
            if (!started) {
                console.log('server did not start: ' + log)
            }
            ttrue(started)
            teq(server.signalCode, null)
        }
    } finally {
        server.kill('SIGKILL')
        await server.exited
        rmSync(work, {recursive: true, force: true})
    }
}
