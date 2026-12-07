/*
    config-directive-errors.tst.ts - A directive that would otherwise do nothing is refused at startup

    An unrecognized sub-command or option, and a limit set in a scope where it is never read, used to be
    accepted silently, so an operator's restriction was absent while the server started cleanly.
 */

import {teq, tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

const PORT = 4680
const PORT2 = 4681

//  Limits read before routing: from the default route of the first host on the listening endpoint
const CONNECTION_LIMITS = [
    'LimitClients 10', 'LimitConnections 10', 'LimitConnectionsPerClient 2', 'LimitKeepAlive 0',
    'LimitRequestsPerClient 2', 'LimitRequestHeader 256', 'LimitRequestHeaderLines 4', 'LimitUri 32',
    'RequestParseTimeout 5secs', 'LimitFrame 32768', 'LimitStreams 10', 'LimitWindow 65535',
]

const TOP_LEVEL_LIMITS = [
    'LimitClients 100', 'LimitConnections 100', 'LimitConnectionsPerClient 100', 'LimitKeepAlive 100',
    'LimitRequestsPerClient 100', 'LimitRequestHeader 32K', 'LimitRequestHeaderLines 64', 'LimitUri 4K',
    'RequestParseTimeout 30secs',
]

/*
    Start a server on "lines", expecting it to refuse the configuration with "message" in its output.
 */
async function expectRefused(name: string, lines: string[], message: string): Promise<void> {
    let work = workDir('config-errors-' + name)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    let conf = resolve(work, 'appweb.conf')
    writeFileSync(conf, [
        `ErrorLog ${work}/error.log level=4`,
        `Listen 127.0.0.1:${PORT}`,
        `Documents ${TESTDIR}/web`,
        ...lines,
        '',
    ].join('\n'))
    let server = spawnServer(['--config', conf], {stdout: 'pipe'})
    let exited = await Promise.race([server.exited, Bun.sleep(5000).then(() => 'timeout')])
    if (exited == 'timeout') {
        server.kill('SIGKILL')
        await server.exited
        console.log(name + ': server started with a configuration that does nothing')
    }
    ttrue(exited != 'timeout')
    teq(server.signalCode, null)
    ttrue(typeof exited == 'number' && exited != 0)
    let output = await new Response(server.stderr).text()
    let log = resolve(work, 'error.log')
    if (existsSync(log)) {
        output += readFileSync(log, 'utf8')
    }
    if (!output.includes(message)) {
        console.log(name + ': expected "' + message + '" but got:\n' + output)
    }
    ttrue(output.includes(message))
    rmSync(work, {recursive: true, force: true})
}

if (!existsSync(BIN)) {
    tskip(`Skip test -- appweb is not built at ${BIN}`)
} else {
    ttrue(await waitForPortFree(PORT))

    //  A sub-command that is not recognized
    await expectRefused('methods', ['<Route ^/m/>', '    Methods GET HEAD', '</Route>'], 'Error in directive "Methods"')
    await expectRefused('language', ['AddLanguageSuffix en en befor'], 'Error in directive "AddLanguageSuffix"')
    await expectRefused('index-order', ['IndexOrder up name'], 'Error in directive "IndexOrder"')
    await expectRefused('listen-flag', [`Listen 127.0.0.1:${PORT2} mutiple`], 'Error in directive "Listen"')

    //  A connection limit inside a Route
    for (let limit of CONNECTION_LIMITS) {
        let name = limit.split(' ')[0]
        await expectRefused('route-' + name, ['<Route ^/small/>', '    ' + limit, '</Route>'],
            name + ' applies to connections')
    }

    //  A connection limit inside a VirtualHost that does not listen: the first host owns the endpoint
    await expectRefused('vhost-LimitUri', [`<VirtualHost 127.0.0.1:${PORT}>`, '    LimitUri 32', '</VirtualHost>'],
        'LimitUri applies to connections')

    //  The same limits at the top level, and in a VirtualHost with its own Listen, are accepted
    let work = workDir('config-errors-accepted')
    rmSync(work, {recursive: true, force: true})
    mkdirSync(work, {recursive: true})
    let conf = resolve(work, 'appweb.conf')
    writeFileSync(conf, [
        `ErrorLog ${work}/error.log level=4`,
        `Listen 127.0.0.1:${PORT} multiple`,
        `Documents ${TESTDIR}/web`,
        `AddHandler fileHandler html txt ""`,
        ...TOP_LEVEL_LIMITS,
        `<VirtualHost 127.0.0.1:${PORT2}>`,
        `    Listen 127.0.0.1:${PORT2}`,
        `    LimitUri 8K`,
        `</VirtualHost>`,
        '',
    ].join('\n'))
    let server = spawnServer(['--config', conf])
    try {
        let started = await waitForServer(PORT) && await waitForServer(PORT2)
        if (!started) {
            let error = server.stderr ? await new Response(server.stderr).text() : ''
            console.log('server did not start: ' + error + readFileSync(resolve(work, 'error.log'), 'utf8'))
        }
        ttrue(started)
    } finally {
        server.kill('SIGKILL')
        await server.exited
        rmSync(work, {recursive: true, force: true})
    }
}
