/*
    digest-nonce-spelling.tst.ts - A Digest nonce has exactly one spelling
 */

import {tget, ttrue} from '@embedthis/testme'
import {createHash} from 'crypto'

const HTTP = tget('TM_HTTP') || "http://127.0.0.1:4100"
const URI = "/auth/digest/digest.html"
const REALM = "example.com"
const USER = "joshua"
const PASSWORD = "pass1"

const md5 = (s: string) => createHash('md5').update(s).digest('hex')

async function challenge(): Promise<string> {
    const response = await fetch(HTTP + URI)
    ttrue(response.status == 401)
    const header = response.headers.get('www-authenticate') || ''
    const match = header.match(/nonce="([^"]*)"/)
    ttrue(match != null)
    return match![1]
}

function authorization(nonce: string): string {
    const cnonce = "0a4f113b"
    const nc = "00000001"
    const ha1 = md5(`${USER}:${REALM}:${PASSWORD}`)
    const ha2 = md5(`GET:${URI}`)
    const response = md5(`${ha1}:${nonce}:${nc}:${cnonce}:auth:${ha2}`)
    return `Digest username="${USER}", realm="${REALM}", nonce="${nonce}", uri="${URI}", ` +
           `qop=auth, nc=${nc}, cnonce="${cnonce}", response="${response}"`
}

/*
    Re-encode the nonce with its timestamp field respelt. The hash, realm and counter are untouched.
 */
function respell(nonce: string, spell: (when: string) => string, sep = ':', prefix = ''): string {
    const [hash, realm, when, counter] = Buffer.from(nonce, 'base64').toString('utf8').split(':')
    return Buffer.from(prefix + [hash, realm, spell(when), counter].join(sep)).toString('base64')
}

async function status(nonce: string): Promise<number> {
    const response = await fetch(HTTP + URI, {headers: {Authorization: authorization(nonce)}})
    return response.status
}

const nonce = await challenge()

//  The server's own spelling authenticates once, and a verbatim replay of nc=1 is refused
ttrue(await status(nonce) == 200)
ttrue(await status(nonce) == 401)

//  Every other spelling of the same timestamp must be refused: it is not a nonce the server issued
const spellings: [string, (w: string) => string][] = [
    ["leading zero", (w) => '0' + w],
    ["0x prefix", (w) => '0x' + w],
    ["upper case", (w) => w.toUpperCase()],
    ["leading space", (w) => ' ' + w],
    ["trailing bytes", (w) => w + 'zz'],
    ["long zero padding", (w) => '0'.repeat(4096) + w],
]
for (const [name, spell] of spellings) {
    const code = await status(respell(nonce, spell))
    if (code != 401) {
        console.log(`nonce respelt with ${name} authenticated with nc=1 again (status ${code})`)
    }
    ttrue(code == 401)
}

//  stok skips empty fields, so doubled or leading separators are further spellings of the same nonce
ttrue(await status(respell(nonce, (w) => w, '::')) == 401)
ttrue(await status(respell(nonce, (w) => w, ':', ':')) == 401)

//  A fresh challenge still authenticates, so the server is not simply refusing everything
ttrue(await status(await challenge()) == 200)
