/*
    dir-absolute.tst.ts - A CGI program is told the upload directory and the staged file as absolute paths

    test/appweb.conf gives the route a relative "UploadDir tmp". A CGI program runs in its own script's directory,
    so a path relative to the server's home would name a different file there.
 */

import {teq, ttrue} from '@embedthis/testme'
import {payload, upload} from './multipart'

const ABSOLUTE = /^(\/|[A-Za-z]:[\\/])/

let reply = await upload('/upload/cgiProgram.cgi?SWITCHES=-e+-p', [
    {name: 'myfile', filename: 'abs.dat', contentType: 'text/plain', value: payload(256)},
], {marker: '</HTML>'})
teq(reply.status, 200)

for (let name of ['CGI_UPLOAD_DIR', 'CGI_FILE_FILENAME_MYFILE', 'CGI_FILE_1_FILENAME']) {
    let m = new RegExp(name + '=([^<\\s]*)').exec(reply.text)
    if (!m || !ABSOLUTE.test(m[1])) {
        console.log(name + ' is not an absolute path: ' + (m ? m[1] : 'missing'))
    }
    ttrue(m != null && ABSOLUTE.test(m[1]))
}
