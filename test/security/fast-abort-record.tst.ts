/*
    fast-abort-record.tst.ts - A request the server abandons sends the FastCGI app an abort record

    The abort was built as a FAST_ABORT_REQUEST record and then re-prefixed as STDIN, so the application received
    an empty STDIN record, which is end of input, and processed the request as complete. A request whose parameters
    fold to one CGI variable name is abandoned after the app has been sent BEGIN_REQUEST.
 */

import {Config} from '@embedthis/ejscript'
import {tskip, ttrue} from '@embedthis/testme'
import {withServer} from './server'

const PORT = 4559
const BACKEND_PORT = 4560
const FAST_ABORT_REQUEST = 2
const FAST_STDIN = 5

if (Config.OS == 'windows') {
    tskip('the FastCGI fixtures are not built on Windows')
    process.exit(0)
}

//  A FastCGI application that records the type of every record it receives and never answers
let types: number[] = []
let pending = Buffer.alloc(0)
const backend = Bun.listen({
    hostname: '127.0.0.1', port: BACKEND_PORT,
    socket: {
        data(socket, chunk) {
            pending = Buffer.concat([pending, Buffer.from(chunk)])
            while (pending.length >= 8) {
                let length = pending.readUInt16BE(4) + pending[6] + 8
                if (pending.length < length) {
                    break
                }
                types.push(pending[1])
                pending = pending.subarray(length)
            }
        },
    },
})

try {
    await withServer('fast-abort-record', PORT, [
        `<Route ^/fast/>`,
        `    Reset pipeline`,
        `    SetHandler fastHandler`,
        `    Methods add POST`,
        `    FastConnect 127.0.0.1:${BACKEND_PORT} min=0 max=1 multiplex=1`,
        `</Route>`,
    ], async () => {
        let response = await fetch(`http://127.0.0.1:${PORT}/fast/app?Admin=1&admin=0`)
        ttrue(response.status == 400, 'parameters that share a CGI variable name are refused')
        await response.text()
        for (let i = 0; i < 40 && !types.includes(FAST_ABORT_REQUEST); i++) {
            await Bun.sleep(100)
        }
        if (!types.includes(FAST_ABORT_REQUEST) || types.indexOf(FAST_STDIN) < types.indexOf(FAST_ABORT_REQUEST)) {
            console.log('record types received:', types.join(' '))
        }
        ttrue(types.includes(FAST_ABORT_REQUEST), 'the app must receive an abort record')
        let abort = types.indexOf(FAST_ABORT_REQUEST)
        let stdin = types.indexOf(FAST_STDIN)
        ttrue(abort >= 0 && (stdin < 0 || abort < stdin), 'the abort reaches the app before any end of input')
    })
} finally {
    backend.stop(true)
}
