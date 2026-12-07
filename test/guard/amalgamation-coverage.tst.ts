/*
    amalgamation-coverage.tst.ts - Every file pak sync writes is named by the amalgamation guard
 */

import {teq, tinfo, tskip} from '@embedthis/testme'
import {execSync} from 'node:child_process'
import {existsSync, readFileSync} from 'node:fs'
import {resolve} from 'node:path'

const TOP = resolve(import.meta.dir, '../..')
const GUARD = resolve(TOP, 'test/utils/check-amalgamation.sh')
const MANIFEST = resolve(TOP, 'bin/vendor-manifest.sh')

//  Files the certs pak leaves alone on sync (certs/README.md documents the set)
const KEPT = /^certs\/(ca|self|test|ec)\.(crt|key)$/

if (!existsSync(GUARD) || !existsSync(MANIFEST)) {
    tskip('no amalgamation guard or vendor manifest here (release archive); run in a full checkout')

} else if (!existsSync(resolve(TOP, '.git'))) {
    tskip('not a git checkout; the guard coverage is checked where the vendored files are tracked')

} else {
    let guard = readFileSync(GUARD, 'utf8').replace(/\r\n/g, '\n')
    let paks = /^PAKS="([^"]*)"/m.exec(readFileSync(MANIFEST, 'utf8'))
    teq(paks != null, true)

    let dirs = paks![1].split(/\s+/).filter(e => e).map(e => e.split(':')[1])
    let tracked: string[] = []
    for (let dir of dirs) {
        let out = execSync(`git -C "${TOP}" ls-files "${dir}"`, {encoding: 'utf8'})
        tracked.push(...out.split(/\r?\n/).filter(f => f && !/\/CLAUDE\.md$/.test(f) && !KEPT.test(f)))
    }
    teq(tracked.length > 0, true)

    //  A guarded file appears as the second argument of a check line, or as the target of a "for f in" loop
    let missing: string[] = []
    for (let file of tracked) {
        let direct = new RegExp('^check\\s+\\S+\\s+' + file.replace(/[.*+?^${}()|[\]\\]/g, '\\$&') + '\\s*$', 'm')
        let dir = file.substring(0, file.lastIndexOf('/'))
        let base = file.substring(file.lastIndexOf('/') + 1)
        //  Any check line of a loop whose list names the file, before that loop's done
        let looped = new RegExp('for f in [^\\n]*\\b' + base.replace(/[.*+?^${}()|[\]\\]/g, '\\$&') +
            '\\b[^\\n]*; do\\n(?:(?!done)[^\\n]*\\n)*?\\s*check \\S+ ' + dir + '/\\$f', 'm')
        if (!direct.test(guard) && !looped.test(guard)) {
            missing.push(file)
        }
    }
    for (let file of missing) {
        console.log('UNGUARDED: pak sync writes ' + file + ' but check-amalgamation.sh does not compare it')
    }
    tinfo(`${tracked.length} pak-written files, ${missing.length} not named by the guard`)
    teq(missing.length, 0)
}
