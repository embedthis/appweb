/*
    workflow-permissions.tst.ts - Every GitHub Actions workflow declares a least-privilege token
 */

import {teq, tinfo, tskip} from '@embedthis/testme'
import {existsSync, readFileSync, readdirSync} from 'node:fs'
import {resolve} from 'node:path'

const TOP = resolve(import.meta.dir, '../..')
const DIR = resolve(TOP, '.github/workflows')

if (!existsSync(DIR)) {
    tskip('no .github/workflows here')

} else {
    let files = readdirSync(DIR).filter(f => /\.ya?ml$/.test(f))
    teq(files.length > 0, true)
    let bad: string[] = []
    for (let f of files) {
        let text = readFileSync(resolve(DIR, f), 'utf8')
        //  Top level: the key starts a line with no indentation
        let block = /^permissions:\s*\n((?:[ \t]+\S[^\n]*\n)+)/m.exec(text)
        if (!block) {
            bad.push(f + ': no top-level permissions block')
            continue
        }
        for (let line of block[1].split('\n').filter(l => l.trim())) {
            let grant = /^\s*([a-z-]+):\s*(read|write|none)\s*$/.exec(line)
            if (!grant) {
                bad.push(f + ': unreadable permissions line: ' + line.trim())
            } else if (grant[2] == 'write' && grant[1] != 'contents' && grant[1] != 'id-token') {
                bad.push(f + ': grants write on ' + grant[1])
            }
        }
    }
    for (let b of bad) {
        console.log('WORKFLOW TOKEN: ' + b)
    }
    tinfo(`${files.length} workflow(s), ${bad.length} without an explicit least-privilege token`)
    teq(bad.length, 0)
}
