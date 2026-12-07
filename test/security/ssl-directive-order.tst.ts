/*
    ssl-directive-order.tst.ts - A host-level SSL directive after a VirtualHost that copied the host's TLS
    configuration must be refused at startup
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, workDir} from './server'

const PORT = 7214
const CERTS = resolve(TESTDIR, '../certs')

//  Return the server's stderr if it refused to start, or null if it started and ran
async function start(name: string, lines: string[]): Promise<string | null> {
    let work = workDir(name)
    let conf = resolve(work, 'appweb.conf')

    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    writeFileSync(conf, [
        `ListenSecure 127.0.0.1:${PORT}`,
        `ServerName main.test`,
        `Documents ${TESTDIR}/web`,
        `SSLCertificateFile ${CERTS}/test.crt`,
        `SSLCertificateKeyFile ${CERTS}/test.key`,
        ...lines,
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

const vhost = [
    `<VirtualHost *:${PORT}>`,
    `    ServerName late.test`,
    `    SSLCertificateFile ${CERTS}/self.crt`,
    `    SSLCertificateKeyFile ${CERTS}/self.key`,
    `</VirtualHost>`,
]
const policy = [`SSLVerifyClient require`, `SSLCACertificateFile ${CERTS}/ca.crt`]

//  Policy before the VirtualHost: the VirtualHost inherits it, accepted
ttrue(await start('ssl-directive-order', [...policy, ...vhost]) == null, 'SSL directives before a VirtualHost are accepted')

//  A TLS directive after a VirtualHost cannot update its inherited policy.
for (let directive of [policy, ['SSLVerifyIssuer off'], ['SSLProtocol -ALL +TLSv1.3'], ['SSLVerifyDepth 2']]) {
    let error = await start('ssl-directive-order', [...vhost, ...directive])
    ttrue(error != null, `${directive[0]} after a VirtualHost that copied the host TLS configuration must be refused`)
    ttrue(error != null && error.includes('inherited this host'), 'the diagnostic must say why')
}

//  A later ListenSecure changes no policy and stays accepted
ttrue(await start('ssl-directive-order', [...vhost, `ListenSecure 127.0.0.1:${PORT + 1}`]) == null,
    'ListenSecure after a VirtualHost is accepted')
