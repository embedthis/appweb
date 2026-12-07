/*
    map-variant-put-delete.tst.ts - PUT and DELETE act on the document the request names, not on the compressed
    variant that Accept-Encoding would select for a GET
 */

import {teq, tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, withServer, workDir} from './server'

const PORT = 50314
const NAME = 'map-variant-put-delete'

if (!existsSync(BIN)) {
    tskip(`Skip test -- appweb is not built at ${BIN}`)
} else {
    let docs = resolve(workDir(NAME), 'web')
    let plain = resolve(docs, 'doc.html')
    let variant = resolve(docs, 'doc.html.gz')

    await withServer(NAME, PORT, [
        '<Route ^/>',
        `    Documents ${docs}`,
        '    Methods set GET, PUT, DELETE',
        '    Map compressed',
        '</Route>',
    ], async () => {
        mkdirSync(docs, {recursive: true})
        writeFileSync(plain, 'PLAIN')
        writeFileSync(variant, 'VARIANT')
        let base = `http://127.0.0.1:${PORT}`
        let gzip = {'Accept-Encoding': 'gzip', Range: 'bytes=0-'}

        //  Content negotiation still selects the variant for a GET
        let response = await fetch(`${base}/doc.html`, {headers: gzip})
        teq(response.headers.get('content-encoding'), 'gzip')

        //  A PUT replaces the document the request names, whatever the client would accept for a GET
        response = await fetch(`${base}/doc.html`, {method: 'PUT', headers: {'Accept-Encoding': 'gzip'}, body: 'UPDATED'})
        teq(response.status, 204)
        teq(readFileSync(plain, 'utf8'), 'UPDATED')
        teq(readFileSync(variant, 'utf8'), 'VARIANT')

        //  The variant is not addressable by its own name
        response = await fetch(`${base}/doc.html.gz`, {method: 'PUT', body: 'X'})
        teq(response.status, 404)

        //  A DELETE removes the document the request names and leaves the variant
        response = await fetch(`${base}/doc.html`, {method: 'DELETE', headers: {'Accept-Encoding': 'gzip'}})
        teq(response.status, 204)
        ttrue(!existsSync(plain))
        ttrue(existsSync(variant))
    })
}
