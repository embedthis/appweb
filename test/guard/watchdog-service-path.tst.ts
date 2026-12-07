/*
    watchdog-service-path.tst.ts - The Windows service is registered and started with a quoted program path

    An unquoted path containing a space ("C:\Program Files\Appweb\bin\appweb.exe") lets Windows run
    "C:\Program.exe" in its place. The watchdog's Windows code is compiled only on Windows, so the quoting is
    checked in the source on every platform.
 */

import {ttrue} from '@embedthis/testme'
import {readFileSync} from 'node:fs'
import {resolve} from 'node:path'

const text = readFileSync(resolve(import.meta.dir, '../../src/watchdog/watchdog.c'), 'utf8').replace(/\r\n/g, '\n')

//  CreateService's binary path argument quotes the native path
let create = text.match(/CreateService\(([\s\S]*?)\);/)
ttrue(create != null, 'the watchdog registers the service with CreateService')
ttrue(create != null && /sfmt\("\\"%s\\"",\s*mprGetNativePath\(path\)\)/.test(create[1]),
    'the registered binary path is quoted')

//  The command the watchdog starts quotes the program, whether found beside the watchdog or configured
ttrue(/path = sfmt\("\\"%s\\\\%s\.exe\\"", mprGetAppDir\(\), ME_NAME\);/.test(text),
    'the default service program path is quoted')
ttrue(/path = sfmt\("\\"%s\\"", app->serviceProgram\);/.test(text), 'a configured service program path is quoted')
