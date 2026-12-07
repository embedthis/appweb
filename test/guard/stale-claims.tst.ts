/*
    stale-claims.tst.ts - Shipped documents claim no platform, framework, file or build system the product lacks
 */

import {ttrue} from '@embedthis/testme'
import {existsSync, readFileSync, readdirSync} from 'node:fs'
import {resolve} from 'node:path'

const TOP = resolve(import.meta.dir, '../..')

let files = ['README.md']
files.push(...readdirSync(resolve(TOP, 'doc/man')).filter(f => f.endsWith('.1')).map(f => 'doc/man/' + f))
files.push(...readdirSync(resolve(TOP, 'src/server')).filter(f => f.endsWith('.conf')).map(f => 'src/server/' + f))

let version = JSON.parse(readFileSync(resolve(TOP, 'package.json'), 'utf8')).version
for (let info of ['doc/user-information.md', `doc/releases/${version}/user-information.md`]) {
    if (existsSync(resolve(TOP, info))) {
        files.push(info)
        break
    }
}

const STALE = [
    /ESP and PHP web frameworks/,
    /\bmax\.conf\b/,
    /\bmain\.me\b/,
    /\bMakeMe\b/,
    /\bappman\b/i,
]

for (let file of files) {
    readFileSync(resolve(TOP, file), 'utf8').split('\n').forEach((line, index) => {
        let stale = STALE.find(pattern => pattern.test(line))
        let platform = /FreeRTOS|ESP32/.test(line) && !/not supported/.test(line)
        if (stale || platform) {
            console.log(`${file}:${index + 1} makes a stale claim: ${line.trim().slice(0, 120)}`)
        }
        ttrue(!stale && !platform)
    })
}

/*
    The user information's build section names the hardening flags an integrator copies into their own build. Every
    hardening flag the project files set must be named there, a flag it says the projects set must be in them, and a
    flag it says they do not set must not be.
 */
let info = files.find(f => f.endsWith('user-information.md'))
let premake = readFileSync(resolve(TOP, 'projects/premake5.lua'), 'utf8')
if (info) {
    let text = readFileSync(resolve(TOP, info), 'utf8')
    let section = (/^### 7\.2 [^\n]*\n([\s\S]*?)(?=^#)/m.exec(text) || ['', ''])[1]
    ttrue(section.length > 0, `${info} has a section 7.2`)

    let hardening = new RegExp('"(-fstack-[a-z-]+|-D_FORTIFY_SOURCE=\\d|-Wl,-z,[^"]+|-fPIE|-pie|' +
        '/(?:GS|DYNAMICBASE|NXCOMPAT|HIGHENTROPYVA|guard:cf|CETCOMPAT))"', 'g')
    let shipped = [...premake.matchAll(hardening)].map(m => m[1])
    ttrue(shipped.includes('-fstack-protector-strong'), 'projects/premake5.lua sets hardening flags')
    for (let flag of new Set(shipped)) {
        let named = section.includes(flag) || (flag == '/guard:cf' && section.includes('Control Flow Guard'))
        if (!named) {
            console.log(`${info} section 7.2 omits ${flag}, which projects/premake5.lua sets`)
        }
        ttrue(named)
    }
    for (let sentence of section.split(/(?<=\.)\s+/)) {
        let negated = /\bdo(es)? not (enable|request|set)\b/.test(sentence)
        let flags = [...sentence.matchAll(/`([^`]+)`/g)].flatMap(m => m[1].split(/\s+/))
            .filter(token => /^(-[A-Za-z]|\/[A-Z])/.test(token))
        for (let flag of flags) {
            let set = premake.includes(`"${flag}"`) || premake.includes(` ${flag}"`) || premake.includes(`"${flag} `)
            if (set == negated) {
                console.log(`${info} section 7.2 says the projects ${negated ? 'do not set' : 'set'} ${flag}: ` +
                    `projects/premake5.lua ${set ? 'sets' : 'does not set'} it`)
            }
            ttrue(set != negated)
        }
    }
}
