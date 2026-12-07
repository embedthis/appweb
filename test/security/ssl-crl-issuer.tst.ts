/*
    ssl-crl-issuer.tst.ts - A client certificate whose issuer has no revocation list is refused when a
    revocation list is configured

    Needs the openssl command.
 */

import {Config} from '@embedthis/ejscript'
import {tskip, ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {TESTDIR, removeDir, spawnServer, waitForPortFree, workDir} from './server'

const PORT = 7218
const CERTS = resolve(TESTDIR, '../certs')
const work = workDir('ssl-crl-issuer')
const pki = resolve(work, 'pki')

function sh(cmd: string): string {
    let proc = Bun.spawnSync(['sh', '-c', cmd], {stdout: 'pipe', stderr: 'pipe'})
    return proc.stdout.toString()
}

/*
    CA A is the suite's test CA. Make an intermediate under it, a leaf under the intermediate, a leaf directly
    under CA A, and a revocation list from each authority.
 */
function makePki() {
    rmSync(work, {recursive: true, force: true})
    mkdirSync(pki, {recursive: true})
    let ext = (ca: boolean) => ca ?
        'basicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\n' :
        'basicConstraints=CA:FALSE\nkeyUsage=digitalSignature\nextendedKeyUsage=clientAuth\n'
    let issue = (name: string, subject: string, issuer: string, issuerKey: string, ca: boolean) => {
        writeFileSync(`${pki}/${name}.ext`, ext(ca))
        sh(`cd ${pki} && openssl req -newkey rsa:2048 -nodes -keyout ${name}.key -out ${name}.csr -subj '${subject}' 2>/dev/null && ` +
           `openssl x509 -req -in ${name}.csr -CA ${issuer} -CAkey ${issuerKey} -CAserial ${pki}/${name}.srl -CAcreateserial -days 2 -out ${name}.crt -extfile ${name}.ext 2>/dev/null`)
    }
    issue('int', '/CN=Intermediate', `${CERTS}/ca.crt`, `${CERTS}/ca.key`, true)
    issue('leaf', '/CN=leaf', `${pki}/int.crt`, `${pki}/int.key`, false)
    issue('direct', '/CN=direct', `${CERTS}/ca.crt`, `${CERTS}/ca.key`, false)
    let crl = (name: string, cert: string, key: string) => {
        mkdirSync(`${pki}/${name}`, {recursive: true})
        writeFileSync(`${pki}/${name}/index.txt`, '')
        writeFileSync(`${pki}/${name}/crlnumber`, '01\n')
        writeFileSync(`${pki}/${name}/ca.cnf`, `[ca]\ndefault_ca = CA_default\n[CA_default]\ndatabase = ${pki}/${name}/index.txt\n` +
            `crlnumber = ${pki}/${name}/crlnumber\ncertificate = ${cert}\nprivate_key = ${key}\ndefault_md = sha256\ndefault_crl_days = 2\n`)
        sh(`openssl ca -config ${pki}/${name}/ca.cnf -gencrl -out ${pki}/${name}.pem 2>/dev/null`)
    }
    crl('crlRoot', `${CERTS}/ca.crt`, `${CERTS}/ca.key`)
    crl('crlInt', `${pki}/int.crt`, `${pki}/int.key`)
    sh(`cat ${pki}/crlRoot.pem ${pki}/crlInt.pem > ${pki}/crlAll.pem`)
}

//  HTTP status of one request, or REFUSED when the handshake did not complete
function get(args: string): string {
    let out = sh(`(printf 'GET /index.html HTTP/1.1\\r\\nHost: localhost\\r\\nConnection: close\\r\\n\\r\\n'; sleep 1) | ` +
                 `openssl s_client -quiet -ign_eof -connect 127.0.0.1:${PORT} -servername localhost ${args} 2>/dev/null`)
    let status = out.match(/^HTTP\/1\.[01] (\d{3})/m)
    return status ? status[1] : 'REFUSED'
}

async function withCrl(crlFile: string, check: string, test: () => void) {
    let conf = resolve(work, 'appweb.conf')
    writeFileSync(conf, [
        `ErrorLog ${work}/error.log level=2`,
        `ListenSecure 127.0.0.1:${PORT}`,
        `Documents ${TESTDIR}/web`,
        `SSLCertificateFile ${CERTS}/test.crt`,
        `SSLCertificateKeyFile ${CERTS}/test.key`,
        `SSLVerifyClient require`,
        `SSLCACertificateFile ${CERTS}/ca.crt`,
        `SSLCARevocationCheck ${check}`,
        `SSLCARevocationFile ${crlFile}`,
        ``,
    ].join('\n'))
    let server = spawnServer(['--config', conf])
    try {
        for (let i = 0; i < 40 && get(`-cert ${pki}/direct.crt -key ${pki}/direct.key`) == 'REFUSED'; i++) {
            await Bun.sleep(250)
        }
        test()
    } finally {
        server.kill('SIGKILL')
        await server.exited
        await waitForPortFree(PORT)
    }
}

if (Config.OS == 'windows') {
    //  The certificate fixture is built through a POSIX shell with POSIX paths
    tskip('the revocation fixture needs a POSIX shell')
    process.exit(0)
}
makePki()
const DIRECT = `-cert ${pki}/direct.crt -key ${pki}/direct.key`
const CHAIN = `-cert ${pki}/leaf.crt -key ${pki}/leaf.key -cert_chain ${pki}/int.crt`

await withCrl(`${pki}/crlAll.pem`, 'chain', () => {
    ttrue(get(DIRECT) == '200', 'a leaf under the root is served when the root has a revocation list')
    ttrue(get(CHAIN) == '200', 'a chain is served when every authority has a revocation list')
})
await withCrl(`${pki}/crlRoot.pem`, 'chain', () => {
    ttrue(get(DIRECT) == '200', 'a leaf under the root is still served with only the root list')
    ttrue(get(CHAIN) == 'REFUSED', 'a leaf whose intermediate has no revocation list must be refused (chain)')
})
await withCrl(`${pki}/crlRoot.pem`, 'leaf', () => {
    ttrue(get(DIRECT) == '200', 'leaf check: a leaf under the root is served')
    ttrue(get(CHAIN) == 'REFUSED', 'leaf check: a leaf whose own issuer has no revocation list must be refused')
})
await removeDir(work)
