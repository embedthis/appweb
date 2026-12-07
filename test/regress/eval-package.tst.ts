/*
    eval-package.tst - An evaluation snapshot ships no CRA documents or SBOM, says it is not a release and writes no
    release record
 */
import {tcontains, tskip, ttrue} from '@embedthis/testme'
import {spawnSync} from 'node:child_process'
import {existsSync, mkdtempSync, readFileSync, rmSync} from 'node:fs'
import {tmpdir} from 'node:os'
import {join} from 'node:path'

const ROOT = join(import.meta.dir, '..', '..')
const BUILD_LIB = join(ROOT, 'bin', 'buildLib.sh')

function readOrEmpty(path: string): string {
    return existsSync(path) ? readFileSync(path, 'utf8') : ''
}

if (process.platform == 'win32') {
    tskip('The packaging script is bash')
} else if (!existsSync(BUILD_LIB)) {
    tskip('The packaging script is not in a source distribution')
} else {
    let dir = mkdtempSync(join(tmpdir(), 'appweb-eval-'))
    try {
        let version = JSON.parse(readFileSync(join(ROOT, 'package.json'), 'utf8')).version
        let record = join(ROOT, 'doc', 'releases', version, 'SHA256SUMS')
        let recordBefore = readOrEmpty(record)
        let env = {...process.env, EVAL_BUILD: '1', PKG_BUILD: join(dir, 'build'), DIST: join(dir, 'dist')}
        delete env.ALLOW_UNSIGNED_DECLARATION

        let result = spawnSync('bash', [BUILD_LIB], {encoding: 'utf8', env})
        ttrue(result.status == 0, `evaluation packaging must succeed: ${result.stderr}`)
        ttrue(!/missing from|No doc\/releases/.test(result.stderr),
            'evaluation packaging must not ask for CRA documents')

        let archive = join(dir, 'build', 'appweb-src.tgz')
        let listing = spawnSync('tar', ['-tzf', archive], {encoding: 'utf8'}).stdout
        for (let name of ['declaration-of-conformity.md', 'user-information.md', 'sbom.json']) {
            ttrue(!listing.includes('/doc/' + name), `an evaluation snapshot must not ship doc/${name}`)
        }
        ttrue(listing.includes(`appweb-${version}/EVALUATION.md`), 'an evaluation snapshot must ship EVALUATION.md')
        let notice = spawnSync('tar', ['-xzOf', archive, `appweb-${version}/EVALUATION.md`], {encoding: 'utf8'}).stdout
        tcontains(notice, 'It is not a release.', 'the notice must say the snapshot is not a release')
        tcontains(notice, 'no EU Declaration of Conformity', 'the notice must say there is no conformity')

        ttrue(readOrEmpty(record) == recordBefore, 'an evaluation snapshot must not write the release record')
    } finally {
        rmSync(dir, {recursive: true, force: true})
    }
}
