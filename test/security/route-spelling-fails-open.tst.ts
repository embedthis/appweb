/*
    route-spelling-fails-open.tst.ts - A route literal that is not the stored spelling of its document stops startup
 */

import {tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, removeDir, spawnServer, waitForServer, workDir} from './server'

const NAME = 'route-spelling-fails-open'
const PORT = 50313
const NFC = 'résumé.txt'
const NFD = 'résumé.txt'

if (process.platform == 'win32') {
    tskip('stored names are probed on POSIX file systems here')
} else if (!existsSync(BIN)) {
    tskip(`appweb is not built at ${BIN}`)
} else {
    let work = workDir(NAME)
    let web = resolve(work, 'web/nfd')
    rmSync(work, {recursive: true, force: true})
    mkdirSync(web, {recursive: true})
    writeFileSync(resolve(web, NFD), 'SYNTH-NFD-STORED\n')
    writeFileSync(resolve(work, 'web/index.html'), 'HELLO\n')
    if (!existsSync(resolve(web, NFC))) {
        rmSync(work, {recursive: true, force: true})
        tskip('this file system does not resolve the NFC spelling to the NFD file')
    } else {
        let conf = resolve(work, 'appweb.conf')
        writeFileSync(conf, [
            `ErrorLog ${work}/error.log level=4`,
            `Listen 127.0.0.1:${PORT}`,
            `Documents ${work}/web`,
            'AddHandler fileHandler html txt ""',
            'User joshua 2fd6e47ff9bb70c0465fd2f5c8e5305e user',
            `<Route ^/nfd/${NFC}$>`,
            '    AuthType basic example.com',
            '    Require user joshua',
            '</Route>',
            '',
        ].join('\n'))

        let server = spawnServer(['--config', conf])
        try {
            let started = await waitForServer(PORT)
            if (started) {
                //  The server must not have started. Show what the misconfiguration serves.
                let response = await fetch(`http://127.0.0.1:${PORT}/nfd/${encodeURIComponent(NFD)}`)
                console.log(`server started despite the route spelling error; /nfd/<NFD> -> ${response.status}`)
                ttrue(response.status != 200)
            }
            ttrue(!started)
            let status = await server.exited
            ttrue(status != 0)
        } finally {
            server.kill('SIGKILL')
            await removeDir(work, server.exited)
        }
    }
}
