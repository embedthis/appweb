/*
    form-login-allow-deny.tst.ts - Address and transport controls on a form-auth block reach its login routes
 */

import {ttrue} from '@embedthis/testme'
import {mkdirSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from '../security/server'

const PORT = 51112
const USERS = ['AuthRealm example.com', 'User alice 65ab8e89c84b98724ba642df0c1c5f2b admin']

async function login(path: string, password: string): Promise<{status: number, location: string}> {
    for (let attempt = 0; ; attempt++) {
        try {
            let response = await fetch(`http://127.0.0.1:${PORT}${path}`, {
                method: 'POST',
                headers: {'Content-Type': 'application/x-www-form-urlencoded', Connection: 'close'},
                body: `username=alice&password=${password}`,
                redirect: 'manual',
                keepalive: false, signal: AbortSignal.timeout(5000),
            })
            await response.text()
            return {status: response.status, location: response.headers.get('location') || ''}
        } catch (err) {
            if (attempt >= 2) {
                throw err
            }
        }
    }
}

async function fetchStatus(path: string, method = 'GET'): Promise<number> {
    //  The server closes the connection after an error response; a reused keep-alive socket may race that close
    for (let attempt = 0; ; attempt++) {
        try {
            let response = await fetch(`http://127.0.0.1:${PORT}${path}`, {method, headers: {Connection: 'close'},
                redirect: 'manual', keepalive: false, signal: AbortSignal.timeout(5000)})
            await response.text()
            return response.status
        } catch (err) {
            if (attempt >= 2) {
                throw err
            }
        }
    }
}

ttrue(await waitForPortFree(PORT))

let work = workDir('form-login-allow-deny')
rmSync(work, {recursive: true, force: true})
for (let dir of ['deny', 'allow', 'secure']) {
    mkdirSync(resolve(work, 'web', dir), {recursive: true})
    writeFileSync(resolve(work, 'web', dir, 'login.html'), 'LOGIN\n')
    writeFileSync(resolve(work, 'web', dir, 'home.html'), 'HOME\n')
}
writeFileSync(resolve(work, 'web', 'index.html'), 'INDEX\n')
let conf = resolve(work, 'appweb.conf')
writeFileSync(conf, [
    `ErrorLog ${work}/error.log level=2`,
    `Listen 127.0.0.1:${PORT}`,
    `Documents ${work}/web`,
    ...USERS,
    '<Route ^/deny/>',
    '    AuthType form example.com /deny/login.html /deny/login /deny/logout /deny/home.html',
    '    Require valid-user',
    '    Deny from 127.0.0.1',
    '</Route>',
    '<Route ^/allow/>',
    '    AuthType form example.com /allow/login.html /allow/login /allow/logout /allow/home.html',
    '    Require valid-user',
    '    Order Allow,Deny',
    '    Allow from 192.0.2.10',
    '</Route>',
    '<Route ^/secure/>',
    '    AuthType form example.com /secure/login.html /secure/login /secure/logout /secure/home.html',
    '    Require valid-user',
    '    Require secure',
    '</Route>',
    '',
].join('\n'))

let server = spawnServer(['--config', conf])
try {
    ttrue(await waitForServer(PORT))

    //  Deny after AuthType form: the login service must deny the address, not verify its password
    let good = await login('/deny/login', 'alice1')
    let bad = await login('/deny/login', 'wrong')
    ttrue(good.status == 403, `a denied address posting the right password gets 403, not ${good.status} ${good.location}`)
    ttrue(bad.status == 403, `a denied address posting a wrong password gets 403, not ${bad.status} ${bad.location}`)
    ttrue(good.location == bad.location, 'the response must not say whether the password was right')
    ttrue(await fetchStatus('/deny/login.html') == 403, 'the login page is denied to a denied address')
    ttrue(await fetchStatus('/deny/home.html') == 403, 'the protected content stays denied')

    //  Allow list after AuthType form: the client is outside the list
    good = await login('/allow/login', 'alice1')
    bad = await login('/allow/login', 'wrong')
    ttrue(good.status == 403, `an address outside the allow list posting the right password gets 403, not ${good.status}`)
    ttrue(bad.status == 403)

    //  Require secure after AuthType form: a plaintext login must be refused, not verified
    good = await login('/secure/login', 'alice1')
    bad = await login('/secure/login', 'wrong')
    ttrue(good.status == 403, `a plaintext login with the right password gets 403, not ${good.status} ${good.location}`)
    ttrue(bad.status == 403, `a plaintext login with a wrong password gets 403, not ${bad.status} ${bad.location}`)
    ttrue(await fetchStatus('/secure/home.html') == 403)
} finally {
    server.kill('SIGKILL')
    await removeDir(work, server.exited)
}
ttrue(await waitForPortFree(PORT))
