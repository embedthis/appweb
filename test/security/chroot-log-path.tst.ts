/*
    chroot-log-path.tst.ts - A log opened before Chroot must be reachable for rotation inside the jail
 */

import {teq, tskip, ttrue} from '@embedthis/testme'
import {existsSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {resolve} from 'node:path'
import {BIN, TESTDIR, spawnServer, workDir} from './server'

//  Never bound: every configuration is refused before the server listens
const PORT = 4724
const OUTSIDE = 'is outside the chroot'
const UNPRIVILEGED = 'Must be super user to use chroot'

/*
    Start the server on "lines" with the working directory "cwd" and return its combined output after it exits.
 */
async function startRefused(name: string, conf: string, lines: string[], cwd: string): Promise<string> {
    writeFileSync(conf, lines.join('\n') + '\n')
    let server = spawnServer(['--config', conf], {stdout: 'pipe', cwd})
    let exited = await Promise.race([server.exited, Bun.sleep(5000).then(() => 'timeout')])
    if (exited == 'timeout') {
        server.kill('SIGKILL')
        await server.exited
        console.log(name + ': server started with a log it cannot rotate')
    }
    ttrue(exited != 'timeout')
    ttrue(typeof exited == 'number' && exited != 0)
    return await new Response(server.stdout).text() + await new Response(server.stderr).text()
}

async function check(name: string, lines: (work: string, jail: string, outside: string) => string[],
        message: string, relativeToJail = false): Promise<void> {
    let work = workDir('chroot-log-' + name)
    let jail = resolve(work, 'jail')
    let outside = resolve(work, 'outside')
    rmSync(work, {recursive: true, force: true})
    mkdirSync(resolve(jail, 'log'), {recursive: true})
    mkdirSync(outside, {recursive: true})
    let conf = resolve(relativeToJail ? jail : work, 'appweb.conf')
    let output = await startRefused(name, conf, [
        ...lines(work, jail, outside),
        `Listen 127.0.0.1:${PORT}`,
        `Documents ${jail}`,
    ], relativeToJail ? jail : work)
    //  The refusal is logged to whichever error log the configuration opened
    for (let log of [resolve(outside, 'error.log'), resolve(jail, 'log/error.log')]) {
        if (existsSync(log)) {
            output += readFileSync(log, 'utf8')
        }
    }
    if (!output.includes(message)) {
        console.log(name + ': expected "' + message + '" but got:\n' + output)
    }
    ttrue(output.includes(message))
    rmSync(work, {recursive: true, force: true})
}

if (!existsSync(BIN)) {
    tskip(`Skip test -- appweb is not built at ${BIN}`)
} else if (process.getuid && process.getuid() == 0) {
    tskip('Skip test -- the refusal path is exercised unprivileged; chroot-directive-root.tst.sh covers root')
} else {
    //  An error log outside the jail is refused by name
    await check('errorlog-outside', (work, jail, outside) => [
        `ErrorLog ${outside}/error.log level=2 size=1MB backup=2`,
        `Chroot ${jail}`,
    ], OUTSIDE)

    //  A trace log outside the jail is refused, although the error log is inside
    await check('tracelog-outside', (work, jail, outside) => [
        `ErrorLog ${jail}/log/error.log level=2`,
        `TraceLog ${outside}/trace.log level=2 size=1MB backup=2`,
        `Chroot ${jail}`,
    ], OUTSIDE)

    //  Logs inside the jail pass the check and reach chroot(2), which is where an unprivileged run stops
    await check('inside', (work, jail, outside) => [
        `ErrorLog ${jail}/log/error.log level=2 size=1MB backup=2`,
        `TraceLog ${jail}/log/trace.log level=2 size=1MB backup=2`,
        `Chroot ${jail}`,
    ], UNPRIVILEGED)

    //  The shipped sample's shape: a relative log in the configuration directory and Chroot "."
    await check('relative', (work, jail, outside) => [
        `ErrorLog log/error.log level=2 size=1MB backup=2`,
        `Chroot .`,
    ], UNPRIVILEGED, true)

    //  Logs on stdout need no relocation
    await check('stdout', (work, jail, outside) => [
        `ErrorLog stdout level=2`,
        `Chroot ${jail}`,
    ], UNPRIVILEGED)
}
