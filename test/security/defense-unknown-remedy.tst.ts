/*
    defense-unknown-remedy.tst.ts - A Defense naming a remedy that does not exist must not start the server
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, workDir} from './server'

const PORT = 4723

async function reject(name: string, directives: string[]): Promise<string | null> {
    let work = workDir(name)
    let conf = resolve(work, 'appweb.conf')
    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    writeFileSync(conf, [`Listen 127.0.0.1:${PORT}`, `Documents ${TESTDIR}/web`, ...directives, ``].join('\n'))
    let killed = false
    let server = spawnServer(['--config', conf])
    try {
        let timer = setTimeout(() => { killed = true; server.kill('SIGKILL') }, 5000)
        let error = server.stderr ? await new Response(server.stderr).text() : ''
        let status = await server.exited
        clearTimeout(timer)
        return killed || status == 0 ? null : error
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
}

let error = await reject('defense-typo', [
    'Defense block REMEDY=bann PERIOD=10mins',
    'Monitor "Errors > 2" 5secs block',
])
ttrue(error != null, 'a Defense with an unknown remedy must stop startup')
ttrue(error != null && error.includes('block'), 'the diagnostic must name the Defense')

error = await reject('defense-no-remedy', ['Defense block PERIOD=10mins', 'Monitor "Errors > 2" 5secs block'])
ttrue(error != null, 'a Defense with no remedy must stop startup')

error = await reject('defense-valid', ['Defense block REMEDY=ban PERIOD=10mins', 'Monitor "Errors > 2" 5secs block'])
ttrue(error == null, 'a Defense with a registered remedy must still be accepted')
