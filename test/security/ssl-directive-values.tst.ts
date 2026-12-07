/*
    ssl-directive-values.tst.ts - SSLVerifyDepth and SSLProtocol refuse values they cannot apply
   
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, workDir} from './server'

const PORT = 7216
const CERTS = resolve(TESTDIR, '../certs')

async function start(name: string, directives: string[]): Promise<string | null> {
    let work = workDir(name)
    let conf = resolve(work, 'appweb.conf')

    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    writeFileSync(conf, [
        `ListenSecure 127.0.0.1:${PORT}`,
        `Documents ${TESTDIR}/web`,
        `SSLCertificateFile ${CERTS}/test.crt`,
        `SSLCertificateKeyFile ${CERTS}/test.key`,
        `SSLCACertificateFile ${CERTS}/ca.crt`,
        ...directives,
        ``,
    ].join('\n'))

    let killed = false
    let server = spawnServer(['--config', conf])
    try {
        let timer = setTimeout(() => {
            killed = true
            server.kill('SIGKILL')
        }, 3000)
        let error = server.stderr ? await new Response(server.stderr).text() : ''
        let status = await server.exited
        clearTimeout(timer)
        return killed || status == 0 ? null : error
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
}

for (let value of ['abc', '-1', '4294967297', '3x', '']) {
    let error = await start('ssl-directive-values', ['SSLVerifyClient require', `SSLVerifyDepth ${value}`])
    ttrue(error != null, `SSLVerifyDepth "${value}" must be refused at startup`)
    ttrue(error != null && error.includes('SSLVerifyDepth'), 'the diagnostic must name the directive')
}
for (let value of ['0', '1', '10']) {
    ttrue(await start('ssl-directive-values', ['SSLVerifyClient require', `SSLVerifyDepth ${value}`]) == null,
        `SSLVerifyDepth ${value} is accepted`)
}

for (let value of ['TLSv13', 'TLSv1.2 TLSv13', '-ALL', '-ALL +TLSv1.1', '+TLSv1.3 -TLSv1.3']) {
    let error = await start('ssl-directive-values', [`SSLProtocol ${value}`])
    ttrue(error != null, `SSLProtocol "${value}" must be refused at startup`)
    ttrue(error != null && error.includes('SSLProtocol'), 'the diagnostic must name the directive')
}
for (let value of ['-ALL +TLSv1.3', '+TLSv1.2 +TLSv1.3', 'ALL -SSLv3 -TLSv1.0 -TLSv1.1', 'TLSv1']) {
    ttrue(await start('ssl-directive-values', [`SSLProtocol ${value}`]) == null, `SSLProtocol ${value} is accepted`)
}
