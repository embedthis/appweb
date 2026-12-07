/*
    upload-urlencoded-encoding.tst - Multipart fields are escaped before CGI urlencoded replay
 */

import {ttrue} from '@embedthis/testme'

import {HOST, send} from './raw'

const boundary = '----upload-urlencoded-boundary'
const path = '/upload/cgiProgram.cgi?SWITCHES=-e+-p'

function check(response: string, text: string): void {
    if (!response.includes(text)) {
        console.log('Missing "' + text + '" in response:\n' + response)
    }
    ttrue(response.includes(text))
}

function reject(response: string, text: string): void {
    if (response.includes(text)) {
        console.log('Unexpected "' + text + '" in response:\n' + response)
    }
    ttrue(!response.includes(text))
}

function part(name: string, value: string): string {
    return [
        '--' + boundary,
        'Content-Disposition: form-data; name="' + name + '"',
        '',
        value,
    ].join('\r\n')
}

function post(body: string): string {
    return [
        'POST ' + path + ' HTTP/1.1',
        'Host: ' + HOST,
        'Connection: close',
        'Content-Type: multipart/form-data; boundary=' + boundary,
        'Content-Length: ' + body.length,
        '',
        body,
    ].join('\r\n')
}

const body = [
    part('user', 'guest&role=admin'),
    part('a&admin', 'x'),
    part('round', '100%+ ok'),
    '--' + boundary + '--',
    '',
].join('\r\n')

const reply = await send(post(body), '</HTML>', true)
check(reply.decoded, '200 OK')
check(reply.decoded, 'PVAR user=guest&role=admin')
check(reply.decoded, 'PVAR a&admin=x')
check(reply.decoded, 'PVAR round=100%+ ok')
reject(reply.decoded, 'PVAR role=admin')
reject(reply.decoded, 'PVAR admin=x')

//  A field name containing "=" could forge a variable in the replay, so the upload is refused
const forged = await send(post([part('a=1&admin', 'x'), '--' + boundary + '--', ''].join('\r\n')), '</html>', true)
check(forged.decoded, '400 Bad Request')
