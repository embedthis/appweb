/*
    config-block-closers.tst.ts - A closing block directive must match the block it closes
 */

import {tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

const PORT = 4691

function configure(name: string, lines: string[]): {work: string, conf: string} {
    let work = workDir(name)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    let conf = resolve(work, 'appweb.conf')
    writeFileSync(conf, [
        `ErrorLog ${work}/error.log level=4`,
        `Listen 127.0.0.1:${PORT}`,
        `Documents ${TESTDIR}/web`,
        `AddHandler fileHandler html txt ""`,
        ...lines,
        '',
    ].join('\n'))
    return {work, conf}
}

async function expectRefused(name: string, lines: string[], message: string): Promise<void> {
    let {work, conf} = configure(name, lines)
    let server = spawnServer(['--config', conf], {stdout: 'pipe'})
    let exited = await Promise.race([server.exited, Bun.sleep(5000).then(() => 'timeout')])
    if (exited == 'timeout') {
        server.kill('SIGKILL')
        await server.exited
    }
    ttrue(exited != 'timeout', `${name}: the server started with mismatched block closers`)
    ttrue(typeof exited == 'number' && exited != 0)
    let output = await new Response(server.stderr).text()
    let log = resolve(work, 'error.log')
    if (existsSync(log)) {
        output += readFileSync(log, 'utf8')
    }
    ttrue(output.includes(message), `${name}: expected "${message}" but got:\n${output}`)
    await removeDir(work, server.exited)
    ttrue(await waitForPortFree(PORT))
}

async function expectAccepted(name: string, lines: string[]): Promise<void> {
    let {work, conf} = configure(name, lines)
    let server = spawnServer(['--config', conf])
    try {
        ttrue(await waitForServer(PORT), `${name}: correctly nested blocks must parse`)
    } finally {
        server.kill('SIGKILL')
        await removeDir(work, server.exited)
    }
    ttrue(await waitForPortFree(PORT))
}

if (!existsSync(BIN)) {
    tskip(`Skip test -- appweb is not built at ${BIN}`)
} else {
    ttrue(await waitForPortFree(PORT))

    let vhost = [`<VirtualHost 127.0.0.1:${PORT}>`, '    ServerName vhost.example.com']
    await expectRefused('closers-vhost-route', [...vhost, '</Route>'],
        'Mismatched block end "</Route>" closes "<VirtualHost"')
    await expectRefused('closers-route-if', ['<Route ^/a/>', '</If>'], 'Mismatched block end "</If>" closes "<Route"')
    await expectRefused('closers-if-route', ['<If BASIC>', '</Route>'], 'Mismatched block end "</Route>" closes "<If"')
    await expectRefused('closers-reroute-route', ['<Route ^/a/>', '</Route>', '<Reroute ^/a/>', '</Route>'],
        'Mismatched block end "</Route>" closes "<Reroute"')
    await expectRefused('closers-crossed', ['<Route ^/a/>', '<If BASIC>', '</Route>', '</If>'],
        'Mismatched block end "</Route>" closes "<If"')
    await expectRefused('closers-vhost-if', [...vhost, '</If>'], 'closes "<VirtualHost"')
    await expectRefused('closers-top', ['</Route>'], 'Too many closing blocks')

    //  Properly nested blocks, and case-insensitive names, still parse
    await expectAccepted('closers-nested', [
        '<Route ^/a/>', '    <If BASIC>', '    </if>', '</route>', '<Reroute ^/a/>', '</reroute>',
        `<VirtualHost 127.0.0.1:${PORT}>`, '    ServerName vhost.example.com', '    <Route ^/b/>', '    </Route>', '</VirtualHost>',
    ])
}
