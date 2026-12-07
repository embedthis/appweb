/*
    default-ciphers.tst.ts - With no SSLCipherSuite, TLS 1.2 offers only forward-secret suites

    The 4443 listener configures no cipher list, so it serves the provider default. A client offering only
    static-RSA key exchange must be refused, and one offering ECDHE must be served.
 */

import {ttrue, tskip} from '@embedthis/testme'
import {get, listening} from './tls'

const URL = 'https://127.0.0.1:4443/index.html'

if (!(await listening(URL))) {
    tskip('no TLS listener in this build')
} else {
    let staticRsa = await get(URL, {insecure: true, cipher: 'AES128-GCM-SHA256:AES256-GCM-SHA384:AES128-SHA256'})
    ttrue(staticRsa.startsWith('FAIL['), `a TLS 1.2 client offering only static-RSA suites was served: ${staticRsa}`)

    let ecdhe = await get(URL, {insecure: true, cipher: 'ECDHE-RSA-AES128-GCM-SHA256'})
    ttrue(ecdhe == '200', `a TLS 1.2 client offering ECDHE-RSA-AES128-GCM-SHA256 was refused: ${ecdhe}`)
}
