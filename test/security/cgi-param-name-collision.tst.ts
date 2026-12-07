/*
    cgi-param-name-collision.tst.ts - Two request parameters must not reach a CGI or FastCGI program as one variable.
 */

import {ttrue} from '@embedthis/testme'
import {exchange} from './wire'
import {TESTDIR, withServer} from './server'

const PORT = 4718

const GATEWAYS: string[] = ['/cgi-bin/cgiProgram']
if (process.platform != 'win32') {
    GATEWAYS.push('/fast-bin/fastProgram')
}

await withServer('cgi-param-name-collision', PORT, [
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
        //  Case fold: Admin and admin are one variable
        let reply = await exchange(PORT, `GET ${path}?Admin=1&admin=0 HTTP/1.1\r\nHost: 127.0.0.1\r\n` +
            `Connection: close\r\n\r\n`, 15000)
        ttrue(/^HTTP\/1.1 400/.test(reply.text), `${path}: case-folded parameter names must be refused: ${reply.text.slice(0, 40)}`)
        ttrue(!reply.text.includes('CGI_ADMIN='), `${path}: no program must run with CGI_ADMIN twice`)

        //  Hyphen fold: a-b and a_b are one variable
        reply = await exchange(PORT, `GET ${path}?a-b=x&a_b=y HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n`, 15000)
        ttrue(/^HTTP\/1.1 400/.test(reply.text), `${path}: hyphen-folded parameter names must be refused: ${reply.text.slice(0, 40)}`)

        //  The same fold through a form body
        let body = 'Admin=1&admin=0'
        reply = await exchange(PORT, `POST ${path} HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n` +
            `Content-Type: application/x-www-form-urlencoded\r\nContent-Length: ${body.length}\r\n\r\n${body}`, 15000)
        ttrue(/^HTTP\/1.1 400/.test(reply.text), `${path}: form parameters that fold must be refused: ${reply.text.slice(0, 40)}`)

        //  Distinct names are still exported
        reply = await exchange(PORT, `GET ${path}?admin=0&a-b=x&other=1 HTTP/1.1\r\nHost: 127.0.0.1\r\n` +
            `Connection: close\r\n\r\n`, 15000)
        ttrue(/^HTTP\/1.1 200/.test(reply.text), `${path}: distinct parameters are served: ${reply.text.slice(0, 40)}`)
        ttrue(reply.text.includes('CGI_ADMIN=0'), `${path}: admin exported once`)
        ttrue(reply.text.includes('CGI_A_B=x'), `${path}: a-b exported as CGI_A_B`)
        ttrue(reply.text.includes('CGI_OTHER=1'), `${path}: other exported`)
    }
})
