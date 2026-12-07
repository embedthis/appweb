/*
    extra-path-interpreter.tst.ts - The interpreter is chosen by the script that runs, not by the request's last segment
 */

import {tskip, ttrue} from '@embedthis/testme'
import {chmodSync, existsSync, mkdirSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, withServer, workDir} from './server'

const NAME = 'extra-path-interpreter'
const CGI_PORT = 50310
const FAST_PORT = 50311
const FAST = resolve(BIN, '../fastProgram')

async function get(port: number, path: string): Promise<{status: number, body: string}> {
    let response = await fetch(`http://127.0.0.1:${port}${path}`)
    return {status: response.status, body: await response.text()}
}

/*
    Documents with an uploaded image carrying a PHP payload, a real PHP script, and a stand-in interpreter that
    reports which file it was given.
 */
function makeFixtures(work: string): {web: string, interp: string} {
    let web = resolve(work, 'web')
    mkdirSync(resolve(web, 'uploads'), {recursive: true})
    writeFileSync(resolve(web, 'uploads/img.jpg'), 'GIF89a\n<?php echo "PWNED"; ?>\n')
    writeFileSync(resolve(web, 'index.html'), 'HELLO\n')
    writeFileSync(resolve(web, 'app.php'), '<?php echo "APP"; ?>\n')
    let interp = resolve(work, 'fakephp')
    writeFileSync(interp, '#!/bin/sh\nprintf "Content-Type: text/plain\\r\\n\\r\\n"\n' +
        'echo "INTERP-RAN SCRIPT_ARG=$1 PATH_INFO=$PATH_INFO"\n')
    chmodSync(interp, 0o755)
    return {web, interp}
}

if (process.platform == 'win32') {
    tskip('uses a POSIX shell interpreter')
} else if (!existsSync(BIN) || !existsSync(FAST)) {
    tskip(`appweb or fastProgram is not built at ${BIN}`)
} else {
    let work = workDir(NAME)
    let {web, interp} = makeFixtures(work)

    //  CGI: the Action interpreter for .php must run only .php scripts
    await withServer(NAME, CGI_PORT, [
        `Documents ${web}`,
        'AddHandler fileHandler html jpg txt ""',
        `Action application/x-php ${interp}`,
        'AddHandler cgiHandler php',
    ], async () => {
        makeFixtures(work)
        //  Controls: the image is a document, the script runs through the interpreter, with and without extra path
        let image = await get(CGI_PORT, '/uploads/img.jpg')
        ttrue(image.status == 200 && image.body.includes('GIF89a') && !image.body.includes('INTERP-RAN'))
        let app = await get(CGI_PORT, '/app.php')
        ttrue(app.status == 200 && app.body.includes('SCRIPT_ARG=' + resolve(web, 'app.php')))
        let extra = await get(CGI_PORT, '/app.php/extra/path')
        ttrue(extra.status == 200 && extra.body.includes('PATH_INFO=/extra/path'))

        //  A trailing .php segment must not run the interpreter on another document
        for (let path of ['/uploads/img.jpg/x.php', '/index.html/x.php', '/uploads/img.jpg/a/b.php']) {
            let result = await get(CGI_PORT, path)
            if (result.body.includes('INTERP-RAN')) {
                console.log(`${path} ran the interpreter on another document: ${result.body.trim()}`)
            }
            ttrue(result.status != 200 && !result.body.includes('INTERP-RAN'))
        }
    })

    //  FastCGI with a launched app: SCRIPT_FILENAME must name a script the route maps to the handler
    await withServer(NAME, FAST_PORT, [
        `Documents ${web}`,
        'AddHandler fileHandler html jpg txt ""',
        `Action application/x-php ${FAST}`,
        'FastConnect 127.0.0.1 launch',
        'AddHandler fastHandler php',
    ], async () => {
        makeFixtures(work)
        let app = await get(FAST_PORT, '/app.php/extra')
        ttrue(app.status == 200 && app.body.includes('SCRIPT_FILENAME=' + resolve(web, 'app.php')) &&
            app.body.includes('PATH_INFO=/extra'))

        let result = await get(FAST_PORT, '/uploads/img.jpg/x.php')
        if (result.body.includes('SCRIPT_FILENAME=')) {
            console.log(`/uploads/img.jpg/x.php reached the FastCGI app: ${result.body.replace(/\s+/g, ' ')}`)
        }
        ttrue(result.status != 200 && !result.body.includes('img.jpg'))
    })
}
