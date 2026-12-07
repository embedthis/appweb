/*
    gateway-held-body.tst.ts - A CGI or FastCGI body of undeclared length is held in memory only up to
    LimitRequestForm. Larger chunked bodies are refused with 411 instead of being buffered up to LimitRequestBody,
    which let one request exhaust LimitMemory. A small chunked body still reaches the gateway.
    Assumes test/appweb.conf: LimitRequestForm 512K.
 */

import {ttrue, tget} from '@embedthis/testme'
import {exchange} from './wire'

const HTTP = tget('TM_HTTP') || '127.0.0.1:4100'
const PORT = Number(HTTP.replace(/^.*:/, ''))
const CHUNK = 'A'.repeat(64 * 1024)

function chunked(path: string, chunks: number): Buffer {
    let head = `POST ${path} HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: text/plain\r\n` +
        `Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n`
    let body = `${CHUNK.length.toString(16)}\r\n${CHUNK}\r\n`.repeat(chunks)
    return Buffer.from(head + body + '0\r\n\r\n', 'latin1')
}

//  FastCGI is ME_UNIX_LIKE only
const GATEWAYS = process.platform == 'win32' ? ['/cgi-bin/cgiProgram'] :
    ['/cgi-bin/cgiProgram', '/fast-bin/fastProgram']

for (let path of GATEWAYS) {
    //  2MB undeclared: above LimitRequestForm, so it must not be held for the gateway
    let reply = await exchange(PORT, chunked(path, 32), 15000, '\r\n\r\n')
    ttrue(/^HTTP\/1.1 411/.test(reply.text), `${path} refuses a large chunked body: ${reply.text.slice(0, 40)}`)

    //  Small undeclared body still reaches the gateway with its decoded length
    reply = await exchange(PORT, chunked(path, 1), 10000, '</HTML>')
    ttrue(reply.text.includes(`CONTENT_LENGTH=${CHUNK.length}`), `${path} gets CONTENT_LENGTH for a small chunked body`)
}

//  Server is still serving
let reply = await exchange(PORT, 'GET /index.html HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n', 5000)
ttrue(/^HTTP\/1.1 200/.test(reply.text), 'server still serving after the refused bodies')
