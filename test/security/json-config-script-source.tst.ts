/*
    json-config-script-source.tst.ts - A JSON configuration with no pipeline.handlers must not serve script source
 */

import {teq, tskip, ttrue} from '@embedthis/testme'
import {cpSync, existsSync, mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

const TOP = resolve(TESTDIR, '..')
const MARKER = 'JSON-CONFIG-SCRIPT-SOURCE'
const SCRIPTS = ['exe', 'cgi', 'cgi-nph', 'out', 'bat', 'cmd', 'pl', 'py', 'php', 'esp']
const PORT = 53110

async function get(port: number, path: string): Promise<{status: number, body: string}> {
    let response
    try {
        response = await fetch(`http://127.0.0.1:${port}${path}`, {signal: AbortSignal.timeout(3000)})
    } catch {
        return {status: 0, body: ''}
    }
    // A sandboxed run can refuse the file body (sendfile); the status alone decides the test
    try {
        return {status: response.status, body: await response.text()}
    } catch {
        return {status: response.status, body: ''}
    }
}

if (!existsSync(BIN)) {
    tskip(`Skip test -- appweb is not built at ${BIN}`)
} else {
    let work = workDir('json-config-script-source')
    ttrue(await waitForPortFree(PORT))
    rmSync(work, {recursive: true, force: true})
    cpSync(resolve(TOP, 'src/server'), work, {recursive: true})
    mkdirSync(resolve(work, 'apps'), {recursive: true})
    let conf = resolve(work, 'install.json')
    writeFileSync(conf, `{ http: { documents: 'web', server: { listen: [ '127.0.0.1:${PORT}' ] } } }\n`)
    for (let ext of SCRIPTS) {
        writeFileSync(resolve(work, `web/probe.${ext}`), MARKER)
    }
    let server = spawnServer(['--config', conf, '--home', work])
    try {
        ttrue(await waitForServer(PORT))
        teq((await get(PORT, '/index.html')).status, 200)
        for (let ext of SCRIPTS) {
            let r = await get(PORT, `/probe.${ext}`)
            if (r.status == 200 || r.body.includes(MARKER)) {
                console.log(`install.json: /probe.${ext} returned ${r.status}: ${r.body}`)
            }
            ttrue(r.status != 200)
            ttrue(!r.body.includes(MARKER))
        }
        // The shipped demo scripts under src/server/web/test must not be served either
        teq((await get(PORT, '/test/test.py')).status, 404)
        teq((await get(PORT, '/test/test.cgi')).status, 404)
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
}
