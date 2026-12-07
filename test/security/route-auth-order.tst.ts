/*
    route-auth-order.tst.ts - An access control directive must precede the routes created inside its block
 */

import {tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, removeDir, spawnServer, waitForPortFree, waitForServer, workDir} from './server'

const PORT = 50590
const USER = 'User alice BF2:16384:NrJyHpvtbSwkwCO8:k0vXHp7ByTvzRN26gNmMPTSY87daV+8p user'

function configure(name: string, lines: string[], json = false): {work: string, conf: string} {
    let work = workDir(name)
    rmSync(work, {recursive: true, force: true})
    mkdirSync(resolve(work, 'alias'), {recursive: true})
    writeFileSync(resolve(work, 'alias', 's.html'), 'ALIAS\n')
    let conf = resolve(work, json ? 'appweb.json' : 'appweb.conf')
    if (json) {
        writeFileSync(conf, lines.join('\n'))
    } else {
        writeFileSync(conf, [
            `ErrorLog ${work}/error.log level=4`,
            `Listen 127.0.0.1:${PORT}`,
            `Documents ${TESTDIR}/web`,
            `AddHandler fileHandler html txt ""`,
            USER,
            ...lines,
            '',
        ].join('\n'))
    }
    return {work, conf}
}

async function expectRefused(name: string, lines: string[], message: string, json = false): Promise<void> {
    let {work, conf} = configure(name, lines, json)
    let server = spawnServer(['--config', conf], {stdout: 'pipe'})
    let exited = await Promise.race([server.exited, Bun.sleep(5000).then(() => 'timeout')])
    if (exited == 'timeout') {
        server.kill('SIGKILL')
        await server.exited
    }
    ttrue(exited != 'timeout', `${name}: the server started with an access control the nested routes never inherited`)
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

async function expectAccepted(name: string, lines: string[], probes: {path: string, status: number}[]): Promise<void> {
    let {work, conf} = configure(name, lines)
    let server = spawnServer(['--config', conf])
    try {
        ttrue(await waitForServer(PORT), `${name}: a correctly ordered block must parse`)
        for (let probe of probes) {
            let response = await fetch(`http://127.0.0.1:${PORT}${probe.path}`, {redirect: 'manual'})
            ttrue(response.status == probe.status, `${name}: ${probe.path} returned ${response.status}, expected ${probe.status}`)
        }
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
    let aliasDir = resolve(workDir('order-alias-nested'), 'alias')

    //  The alias and nested route inherit access controls when created.
    await expectRefused('order-alias-nested', [
        '<Route ^/admin/>',
        `    Alias /admin/static/ ${aliasDir}`,
        '    <Route ^/admin/api/>',
        '    </Route>',
        '    AuthType basic example.com',
        '    Require valid-user',
        '</Route>',
    ], 'AuthType for route "^/admin/" comes after 2 routes')

    //  Server-level authentication appended after a <Route> block: the route served without credentials
    await expectRefused('order-server-after-route', [
        '<Route ^/app/>',
        '</Route>',
        'AuthType basic example.com',
        'Require valid-user',
    ], 'AuthType for route "/" comes after 1 route')

    //  Require after a nested route: the nested route admitted every authenticated user, not only alice
    await expectRefused('order-require-after-nested', [
        '<Route ^/admin/>',
        '    AuthType basic example.com',
        '    <Route ^/admin/api/>',
        '    </Route>',
        '    Require user alice',
        '</Route>',
    ], 'Require for route "^/admin/" comes after 1 route')

    //  Allow/Deny and Order after a nested route
    await expectRefused('order-deny-after-nested', [
        '<Route ^/admin/>',
        '    <Route ^/admin/api/>',
        '    </Route>',
        '    Order Allow,Deny',
        '    Allow from 127.0.0.1',
        '</Route>',
    ], 'Order for route "^/admin/" comes after 1 route')

    //  A virtual host created before the server-level AuthType served every client
    await expectRefused('order-vhost-before-auth', [
        `<VirtualHost 127.0.0.1:${PORT}>`,
        '    ServerName vhost.example.com',
        '</VirtualHost>',
        'AuthType basic example.com',
        'Require valid-user',
    ], 'AuthType for route "/" comes after 1 route')

    //  A reopened route that already has nested routes cannot be given a new control either
    await expectRefused('order-reroute', [
        '<Route ^/admin/>',
        '    <Route ^/admin/api/>',
        '    </Route>',
        '</Route>',
        '<Reroute ^/admin/>',
        '    AuthType basic example.com',
        '</Reroute>',
    ], 'AuthType for route "^/admin/" comes after 1 route')

    //  The JSON front end orders keys as written: routes before auth is the same mistake
    await expectRefused('order-json', [
        '{ http: {',
        `    documents: "${TESTDIR}/web",`,
        `    server: { listen: [ "127.0.0.1:${PORT}" ] },`,
        '    pipeline: { handlers: "fileHandler" },',
        '    auth: { users: { alice: { password: "BF2:16384:NrJyHpvtbSwkwCO8:k0vXHp7ByTvzRN26gNmMPTSY87daV+8p", roles: ["user"] } } },',
        '    routes: [ {',
        '        pattern: "^/admin/",',
        '        routes: [ { pattern: "^/admin/api/" } ],',
        '        auth: { type: "basic", realm: "example.com", require: { users: "*" } }',
        '    } ]',
        '} }',
    ], 'http.auth.type for route "^/admin/" comes after 1 route', true)

    //  Controls first, then the nested routes: parses, and the nested routes inherit the requirement (the form
    //  login page is inherited too, so an unauthenticated request is redirected to it).
    //  The form login routes are created by AuthType itself and must not count as nested routes.
    await expectAccepted('order-correct', [
        'AuthType form example.com /login.html /login /logout /',
        'Require valid-user',
        '<Route ^/admin/>',
        '    AuthType basic example.com',
        '    Require valid-user',
        `    Alias /admin/static/ ${aliasDir}`,
        '    <Route ^/admin/api/>',
        '    </Route>',
        '</Route>',
        '<Route ^/pub/>',
        '    AuthType none',
        '</Route>',
    ], [
        {path: '/admin/index.html', status: 302},
        {path: '/admin/api/index.html', status: 302},
        {path: '/admin/static/s.html', status: 302},
        {path: '/index.html', status: 302},
        {path: '/pub/index.html', status: 404},
    ])

    //  Basic authentication answers 401 on the route and on every route created inside it
    await expectAccepted('order-basic', [
        '<Route ^/admin/>',
        '    AuthType basic example.com',
        '    Require valid-user',
        `    Alias /admin/static/ ${aliasDir}`,
        '    <Route ^/admin/api/>',
        '    </Route>',
        '</Route>',
    ], [
        {path: '/admin/index.html', status: 401},
        {path: '/admin/api/index.html', status: 401},
        {path: '/admin/static/s.html', status: 401},
        {path: '/index.html', status: 200},
    ])
}
