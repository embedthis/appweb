/*
    documents-omitted-refused.tst.ts - A configuration that omits Documents must not start and serve the server home
 */

import {teq, tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

const SECRET = 'DOCUMENTS-OMITTED-HOME-SECRET'

async function status(port: number, path: string): Promise<number> {
    try {
        let response = await fetch(`http://127.0.0.1:${port}${path}`, {signal: AbortSignal.timeout(3000)})
        return response.status
    } catch {
        return 0
    }
}

function prepare(name: string, file: string, text: string): string {
    let work = workDir(name)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(resolve(work, 'web'), {recursive: true})
    writeFileSync(resolve(work, 'web/index.html'), '<html>ok</html>')
    writeFileSync(resolve(work, 'auth.conf'), `# ${SECRET}\n`)
    writeFileSync(resolve(work, 'server.key'), SECRET)
    writeFileSync(resolve(work, file), text)
    return work
}

async function expectRefused(name: string, file: string, text: string, port: number) {
    ttrue(await waitForPortFree(port))
    let work = prepare(name, file, text)
    let server = spawnServer(['--config', resolve(work, file), '--home', work], {cwd: work})
    try {
        /*
            The default documents directory is the directory the server was started in, which is the server home
            when started from it (the normal deployment) and the test's own directory here. Either way it is a
            directory that was never meant to be served. Startup must stop.
         */
        let started = await waitForServer(port)
        if (started) {
            console.log(`${name}: started with no Documents; /auth.conf -> ${await status(port, '/auth.conf')}, ` +
                `/server.key -> ${await status(port, '/server.key')}, /server.ts -> ${await status(port, '/server.ts')}`)
        }
        ttrue(!started)
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
}

async function expectStarted(name: string, file: string, text: string, port: number) {
    ttrue(await waitForPortFree(port))
    let work = prepare(name, file, text)
    let server = spawnServer(['--config', resolve(work, file), '--home', work])
    try {
        ttrue(await waitForServer(port))
        teq(await status(port, '/index.html'), 200)
        teq(await status(port, '/auth.conf'), 404)
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
}

if (!existsSync(BIN)) {
    tskip(`Skip test -- appweb is not built at ${BIN}`)
} else {
    await expectRefused('nodocs-conf', 'appweb.conf',
        'Listen 127.0.0.1:53111\nErrorLog error.log level=2\nAddHandler fileHandler\n', 53111)
    await expectRefused('nodocs-conf-default-handler', 'appweb.conf',
        'Listen 127.0.0.1:53112\nErrorLog error.log level=2\n', 53112)
    await expectRefused('nodocs-json', 'appweb.json',
        '{ http: { server: { listen: [ "127.0.0.1:53113" ] } } }\n', 53113)
    await expectStarted('docs-conf', 'appweb.conf',
        'Listen 127.0.0.1:53114\nErrorLog error.log level=2\nDocuments web\nAddHandler fileHandler\n', 53114)
    await expectStarted('docs-json', 'appweb.json',
        '{ http: { documents: "web", server: { listen: [ "127.0.0.1:53115" ] } } }\n', 53115)
}
