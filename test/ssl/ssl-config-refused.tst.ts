/*
    ssl-config-refused.tst.ts - SSL configuration that would not be enforced must fail config parse

    The TLS handshake applies only the host's policy, so a route-level SSLVerifyClient would never be enforced.
    An unknown SSLVerifyClient value must not yield a listener that serves clients with no certificate.
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, workDir} from '../security/server'

const PORT = 7212
const CERTS = resolve(TESTDIR, '../certs')

//  Return the server's stderr if it refused to start, or null if it started and ran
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

for (let directive of ['SSLVerifyClient on', 'SSLVerifyDepth 3', 'SSLCipherSuite HIGH', 'SSLProtocol +TLSv1.3']) {
    let error = await start('ssl-config-refused', ['<Route ^/admin/>', `    ${directive}`, '</Route>'])
    ttrue(error != null, `${directive} inside a Route must be refused at startup`)
    ttrue(error != null && error.includes('not valid inside a Route'), 'the diagnostic must say why')
}

ttrue(await start('ssl-config-refused', ['SSLVerifyClient on']) == null, 'host-level SSLVerifyClient is accepted')

for (let mode of ['required', 'yes', 'Require']) {
    let error = await start('ssl-config-refused', [`SSLVerifyClient ${mode}`])
    ttrue(error != null, `SSLVerifyClient ${mode} must be refused at startup`)
    ttrue(error != null && error.includes(`"${mode}"`), 'the diagnostic must name the value')
}
for (let mode of ['require', 'optional', 'none', 'on', 'off']) {
    ttrue(await start('ssl-config-refused', [`SSLVerifyClient ${mode}`]) == null, `SSLVerifyClient ${mode} is accepted`)
}
