/*
    noconfig-script-source.tst.ts - "appweb DOCUMENTS IP:PORT" (no configuration file) refuses script source
    the way the shipped appweb.conf does
 */

import {tskip, ttrue} from '@embedthis/testme'
import {chmodSync, existsSync, mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, removeDir, spawnServer, waitForPortFree, workDir} from './server'

const PORT = 4682
const MARKER = 'NOCONFIG-SCRIPT-SOURCE'
const SCRIPTS = ['exe', 'cgi', 'cgi-nph', 'out', 'bat', 'cmd', 'pl', 'py', 'php', 'esp']

async function get(path: string): Promise<{status: number, body: string}> {
    try {
        let response = await fetch(`http://127.0.0.1:${PORT}${path}`, {signal: AbortSignal.timeout(3000)})
        return {status: response.status, body: await response.text()}
    } catch {
        return {status: 0, body: ''}
    }
}

if (!existsSync(BIN)) {
    tskip(`Skip test -- appweb is not built at ${BIN}`)
} else {
    let work = workDir('noconfig-script-source')
    rmSync(work, {recursive: true, force: true})
    mkdirSync(resolve(work, 'docs'), {recursive: true})
    //  The server refuses to start in a group or world writable directory
    chmodSync(work, 0o755)
    writeFileSync(resolve(work, 'docs/index.html'), 'hello')
    for (let ext of SCRIPTS) {
        writeFileSync(resolve(work, `docs/probe.${ext}`), MARKER)
    }
    ttrue(await waitForPortFree(PORT))
    let server = spawnServer(['docs', `127.0.0.1:${PORT}`], {cwd: work})
    try {
        let started = false
        for (let i = 0; i < 40 && !started; i++) {
            started = (await get('/index.html')).status == 200
            if (!started) {
                await Bun.sleep(250)
            }
        }
        ttrue(started)
        for (let ext of SCRIPTS) {
            let r = await get(`/probe.${ext}`)
            if (r.status == 200 || r.body.includes(MARKER)) {
                console.log(`/probe.${ext} returned ${r.status}: ${r.body}`)
            }
            ttrue(r.status != 200)
            ttrue(!r.body.includes(MARKER))
        }
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
}
