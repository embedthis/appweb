/*
    macos-release-strip.tst.ts - The macOS release link strips local symbols, as the Linux and FreeBSD release does
 */

import {ttrue} from '@embedthis/testme'
import {existsSync, readdirSync, readFileSync} from 'node:fs'
import {resolve} from 'node:path'

const ROOT = resolve(import.meta.dir, '../..')
const GMAKE = resolve(ROOT, 'projects/gmake2')
const XCODE = resolve(ROOT, 'projects/xcode')
const STRIP = '-Wl,-x'

function check(ok: boolean, what: string): void {
    if (!ok) {
        console.log(what)
    }
    ttrue(ok)
}

//  gmake2: every release_macosx link line strips, debug and test keep their symbols
for (let file of readdirSync(GMAKE).filter(f => f.endsWith('.make'))) {
    let text = readFileSync(resolve(GMAKE, file), 'utf8')
    for (let section of text.split(/\n(?:else )?ifeq \(\$\(config\),/).slice(1)) {
        let config = section.slice(0, section.indexOf(')'))
        let ldflags = (/ALL_LDFLAGS \+=.*/.exec(section) || [''])[0]
        if (config == 'release_macosx') {
            check(ldflags.includes(STRIP), `${file} ${config}: release link does not strip local symbols`)
        } else if (config == 'test_macosx' || config == 'debug_macosx') {
            check(!ldflags.includes(STRIP), `${file} ${config}: symbols are needed for sanitizer reports and debugging`)
        }
    }
}

//  xcode: the release configuration's OTHER_LDFLAGS strips
for (let dir of readdirSync(XCODE).filter(f => f.endsWith('.xcodeproj'))) {
    let text = readFileSync(resolve(XCODE, dir, 'project.pbxproj'), 'utf8')
    let release = /\/\* release \*\/ = \{\s*isa = XCBuildConfiguration;[\s\S]*?name = release;/g
    let found = false
    for (let block of text.match(release) || []) {
        if (block.includes('OTHER_LDFLAGS')) {
            found = true
            check(block.includes(STRIP), `${dir}: xcode release does not strip local symbols`)
        }
    }
    check(found, `${dir}: no release configuration with OTHER_LDFLAGS`)
}

//  The linked product, when a macOS release build is present
if (process.platform == 'darwin') {
    let lib = resolve(ROOT, 'build/bin/libappweb.dylib')
    let config = resolve(ROOT, 'build/.config')
    if (existsSync(lib) && existsSync(config) && readFileSync(config, 'utf8').trim() == 'release_macosx') {
        let proc = Bun.spawnSync(['nm', lib], {stdout: 'pipe', stderr: 'pipe'})
        let locals = proc.stdout.toString().split('\n').filter(line => / t /.test(line))
        check(locals.length == 0, `libappweb.dylib release carries ${locals.length} local symbols`)
    }
}
