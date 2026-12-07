/*
    cgi-prefix-shadow.tst.ts - No CgiPrefix lets a request parameter take the name of a server variable.
 */

import {ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {exchange} from './wire'
import {TESTDIR, removeDir, spawnServer, waitForPortFree, withServer, workDir} from './server'

const PORT = 4717

const GATEWAYS: string[] = ['/cgi-bin/cgiProgram']
if (process.platform != 'win32') {
    GATEWAYS.push('/fast-bin/fastProgram')
}

await withServer('cgi-prefix-shadow', PORT, [
    `CgiPrefix REMOTE_`,
    `ScriptAlias /cgi-bin/ "${TESTDIR}/cgi-bin/" cgiHandler`,
    `<if FAST_MODULE>`,
    `<Route ^/fast-bin/(.*)$>`,
    `    AddHandler fastHandler`,
    `    Prefix /fast-bin`,
    `    Documents ${TESTDIR}/fast-bin`,
    `    FastConnect 127.0.0.1:0 launch keep min=1 max=1 maxRequests=unlimited timeout=5mins multiplex=1 wait=60secs`,
    `    Target run $1`,
    `</Route>`,
    `</if>`,
], async () => {
    for (let path of GATEWAYS) {
        let reply = await exchange(PORT, `GET ${path}?USER=admin&FOO=1 HTTP/1.1\r\nHost: 127.0.0.1\r\n` +
            `Connection: close\r\n\r\n`, 15000)
        ttrue(/^HTTP\/1.1 200/.test(reply.text), `${path}: ${reply.text.slice(0, 40)}`)
        ttrue(!reply.text.includes('REMOTE_USER=admin'), `${path}: a parameter must not become REMOTE_USER`)
        ttrue(reply.text.includes('REMOTE_FOO=1'), `${path}: an ordinary parameter is still exported`)
    }
})

//  A prefix that the handlers fold to HTTP_ is refused at startup like HTTP_ itself
let work = workDir('cgi-prefix-shadow-http')
rmSync(work, {recursive: true, force: true})
mkdirSync(work, {recursive: true})
let conf = resolve(work, 'appweb.conf')
writeFileSync(conf, [`ErrorLog ${work}/error.log level=4`, `Listen 127.0.0.1:${PORT}`, `Documents ${TESTDIR}/web`,
    `AddHandler fileHandler html txt ""`, `CgiPrefix HTTP-`, ''].join('\n'))
let server = spawnServer(['--config', conf], {stdout: 'pipe'})
let exited = await Promise.race([server.exited, Bun.sleep(5000).then(() => 'timeout')])
if (exited == 'timeout') {
    server.kill('SIGKILL')
    await server.exited
}
ttrue(typeof exited == 'number' && exited != 0, 'CgiPrefix HTTP- must stop startup')
let output = await new Response(server.stderr).text()
if (existsSync(resolve(work, 'error.log'))) {
    output += readFileSync(resolve(work, 'error.log'), 'utf8')
}
ttrue(output.includes('CgiPrefix'), `expected a CgiPrefix diagnostic:\n${output}`)
await removeDir(work, server.exited)
ttrue(await waitForPortFree(PORT))
