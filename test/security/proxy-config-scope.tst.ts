/*
    proxy-config-scope.tst.ts - <ProxyConfig> configures the backend connection, never the public listener
 */

import {teq, tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, removeDir, spawnServer, waitForPortFree, workDir} from './server'

const PORT = 4690
const CERTS = resolve(TESTDIR, '../certs')

function configure(name: string, lines: string[]): {work: string, conf: string} {
    let work = workDir(name)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    let conf = resolve(work, 'appweb.conf')
    writeFileSync(conf, [
        `ErrorLog ${work}/error.log level=4`,
        `ListenSecure 127.0.0.1:${PORT}`,
        `Documents ${TESTDIR}/web`,
        `AddHandler fileHandler html txt ""`,
        `SSLCertificateFile ${CERTS}/test.crt`,
        `SSLCertificateKeyFile ${CERTS}/test.key`,
        ...lines,
        '',
    ].join('\n'))
    return {work, conf}
}

//  Status of a plain HTTPS request that presents no client certificate, or 0 if the handshake failed
async function plainGet(): Promise<number> {
    for (let i = 0; i < 40; i++) {
        try {
            let response = await fetch(`https://127.0.0.1:${PORT}/index.html`,
                {tls: {rejectUnauthorized: false}, signal: AbortSignal.timeout(1000)})
            return response.status
        } catch {
        }
        await Bun.sleep(250)
    }
    return 0
}

async function expectServed(name: string, lines: string[]): Promise<void> {
    let {work, conf} = configure(name, lines)
    let server = spawnServer(['--config', conf])
    try {
        teq(await plainGet(), 200, `${name}: the listener must not pick up the <ProxyConfig> client policy`)
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
    ttrue(await waitForPortFree(PORT))
}

async function expectRefused(name: string, lines: string[], message: string): Promise<void> {
    let {work, conf} = configure(name, lines)
    let server = spawnServer(['--config', conf], {stdout: 'pipe'})
    let exited = await Promise.race([server.exited, Bun.sleep(5000).then(() => 'timeout')])
    if (exited == 'timeout') {
        server.kill('SIGKILL')
        await server.exited
    }
    ttrue(exited != 'timeout', `${name}: the server started with a bad configuration`)
    ttrue(typeof exited == 'number' && exited != 0)
    let output = await new Response(server.stderr).text()
    let log = resolve(work, 'error.log')
    if (existsSync(log)) {
        output += readFileSync(log, 'utf8')
    }
    ttrue(output.includes(message), `${name}: expected "${message}" but got:\n${output}`)
    await removeDir(work, server.exited)
    ttrue(await waitForPortFree(PORT))
}

const BLOCK = [
    '    <ProxyConfig>',
    '        SSLVerifyClient on',
    `        SSLCACertificateFile ${CERTS}/ca.crt`,
    '        SSLProtocol +TLSv1.3',
    '    </ProxyConfig>',
]
const CONNECT = '    ProxyConnect 127.0.0.1:9 ssl'

if (!existsSync(BIN)) {
    tskip(`Skip test -- appweb is not built at ${BIN}`)
} else {
    ttrue(await waitForPortFree(PORT))

    //  Both orders leave the listener alone
    await expectServed('proxy-scope-connect-first',
        ['<Route ^/p/>', '    SetHandler proxyHandler', CONNECT, ...BLOCK, '</Route>'])
    await expectServed('proxy-scope-block-first',
        ['<Route ^/p/>', '    SetHandler proxyHandler', ...BLOCK, CONNECT, '</Route>'])
    await expectServed('proxy-scope-block-only',
        ['<Route ^/p/>', '    SetHandler proxyHandler', ...BLOCK, '</Route>'])

    //  ProxyConnect must not replace the SSL object of a host default route
    await expectServed('proxy-scope-toplevel-connect', [CONNECT.trim()])

    //  Scope and pairing
    await expectRefused('proxy-scope-toplevel', ['<ProxyConfig>', '</ProxyConfig>'], '<ProxyConfig> is valid only inside')
    await expectRefused('proxy-scope-stray-close', ['<Route ^/p/>', '    </ProxyConfig>', '</Route>'],
        'Mismatched block end "</ProxyConfig>" closes "<Route"')
    await expectRefused('proxy-scope-stray-top', ['</ProxyConfig>'], 'Too many closing blocks')
}
