/*
    extra-path-dotted-prefix.tst.ts - A guarded script stays guarded when the alias prefix contains a dot
 */

import {tskip, ttrue} from '@embedthis/testme'
import {chmodSync, existsSync, mkdirSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, withServer, workDir} from './server'

const NAME = 'extra-path-dotted-prefix'
const PORT = 50312
const JOSHUA = 'Basic ' + Buffer.from('joshua:pass1').toString('base64')

async function get(path: string, auth?: string): Promise<{status: number, body: string}> {
    let headers: Record<string, string> = {}
    if (auth) {
        headers['Authorization'] = auth
    }
    let response = await fetch(`http://127.0.0.1:${PORT}${path}`, {headers})
    return {status: response.status, body: await response.text()}
}

function makeScripts(dir: string) {
    mkdirSync(dir, {recursive: true})
    for (let name of ['secret.cgi', 'open.cgi']) {
        writeFileSync(resolve(dir, name), '#!/bin/sh\nprintf "Content-Type: text/plain\\r\\n\\r\\n"\n' +
            `echo "RAN=${name} SCRIPT_NAME=$SCRIPT_NAME PATH_INFO=$PATH_INFO"\n`)
        chmodSync(resolve(dir, name), 0o755)
    }
}

if (process.platform == 'win32') {
    tskip('uses POSIX shell scripts')
} else if (!existsSync(BIN)) {
    tskip(`appweb is not built at ${BIN}`)
} else {
    let dir = resolve(workDir(NAME), 'cgi-bin')
    await withServer(NAME, PORT, [
        'User joshua 2fd6e47ff9bb70c0465fd2f5c8e5305e user',
        '<Route ^/api.v1/secret.cgi$>',
        '    AuthType basic example.com',
        '    Require user joshua',
        `    Documents ${dir}`,
        '    AddHandler cgiHandler cgi',
        '    Target run secret.cgi',
        '</Route>',
        'AddHandler cgiHandler cgi',
        `ScriptAlias /api.v1/ ${dir}`,
    ], async () => {
        makeScripts(dir)
        //  Controls: the guard holds on the exact path and admits joshua
        ttrue((await get('/api.v1/secret.cgi')).status == 401)
        let joshua = await get('/api.v1/secret.cgi', JOSHUA)
        ttrue(joshua.status == 200 && joshua.body.includes('RAN=secret.cgi'))

        //  Extra path after the guarded script must not run it without credentials
        for (let path of ['/api.v1/secret.cgi/x', '/api.v1/secret.cgi/', '/api.v1/secret.cgi%2Fx']) {
            let result = await get(path)
            if (result.body.includes('RAN=secret.cgi')) {
                console.log(`${path} ran the guarded script unauthenticated: ${result.body.trim()}`)
            }
            ttrue(result.status != 200 && !result.body.includes('RAN=secret.cgi'))
        }

        //  An unguarded script under the dotted prefix keeps its extra path, with CGI variables naming the script
        let open = await get('/api.v1/open.cgi/x')
        ttrue(open.status == 200 && open.body.includes('RAN=open.cgi SCRIPT_NAME=/api.v1/open.cgi PATH_INFO=/x'))
    })
}
