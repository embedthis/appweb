# Appweb v9.3.0 Release Notes

**Release Date**: 2026-12-07

## Overview

Appweb 9.3.0 is a security release. It is the result of two further internal security audits of Appweb and of the HTTP and MPR libraries it is built on, and it closes several hundred defects. The most serious are in routing and access control: several configurations that read as protected served requests without authentication, and a Windows batch CGI could be made to run arbitrary commands. Other areas with significant fixes are mutual TLS, request framing and HTTP/2, CGI, FastCGI and reverse proxy handling, uploads, sessions, logging and the build. Defaults are tightened throughout: TLS 1.2 is the minimum protocol, prior-knowledge HTTP/2 over cleartext is off, session cookies are `SameSite=Lax` and host-only, core dumps are off and log files are private.

This is a **breaking** release. Several configurations that started in 9.2.0 now fail at startup, because they did not do what they said, and a number of malformed or ambiguous requests now receive an error. See Compatibility before upgrading. Upgrading is recommended for all deployments.

Some security statements in the 9.2.0 release notes and user information were not true of 9.2.0. They are listed under Corrections to the 9.2.0 Documentation, with the fix that makes each one true in 9.3.0.


## Security Fixes

The severity of each item is the manufacturer's assessment for a deployment that uses the affected feature. Unless stated otherwise each was found by the manufacturer's own security review.

### Routing and access control

- **High**: Fixed a pattern that needs a regular-expression engine being dropped in a build without PCRE2. A `Route`, `Param` or `RequestHeader` pattern such as `^/(admin|private)/` was logged and ignored, the route never matched, and its `AuthType` and `Require` were lost, so the paths it was meant to protect were served by another route without credentials. An invalid pattern in a PCRE2 build was dropped the same way. Both are now a configuration error naming the pattern, and the server stops.
- **High**: Fixed `Require secure` failing open. Over plain HTTP the protected route was skipped and the request fell through to the next route, often one without authentication that served the same files. An insecure request now receives 403.
- **High**: Fixed a route's `Methods` restriction failing open. On a route with `AuthType` or `Allow`/`Deny`, a method outside the route's list fell through to an unprotected route, so a POST to a GET-only protected route was served without authentication. It now receives 405 with an `Allow` header.
- **High**: Fixed a negated route (`<Route !^/public/>`) being skipped by the router when it followed a positive route with the same leading text, which served its URIs without authentication depending only on declaration order. Fixed the router's quick pre-check ignoring a top-level alternation (`^/private|^/secret`) or an optional final character (`^/admins?/`), with the same effect.
- **High**: Fixed `Require` under a nested `AuthType none` passing the startup check and then being ignored. `AuthType none` now discards the inherited requirement, and a `Require` with no authentication type in scope stops startup.
- **High**: Fixed `Allow`, `Deny` and `Order` restricting nobody: an allow list never excluded a client, and `all` was ignored. They now follow Apache ordering semantics for single addresses and `all`. An address that can never match the client, such as a network, prefix or host name, now stops startup, and `all` is matched in any case.
- **High**: Fixed an access control (`AuthType`, `Require`, `Allow`, `Deny` or `Order`) written after a nested `Route`, `Alias`, `ScriptAlias`, `Redirect` or `VirtualHost` in the same block not reaching the nested block, which then served its URIs without it. Such a directive now stops startup. Fixed routes nested inside a negated route, including the form login route and aliases, taking on the negation and serving protected content without authentication.
- **High**: Fixed a block closer that did not match its opener, such as a `<VirtualHost>` closed by `</Route>`, detaching the virtual host from its endpoints. A mismatched closer now stops startup. Fixed an `Include` whose pattern matches no file, and a JSON include that is unreadable or malformed, being skipped while the server started without their settings. Both now stop startup; the new `IncludeOptional` directive, and `{ optional: 'pattern' }` in JSON, accept a pattern that matches nothing.
- **High**: Fixed a boolean directive value that is not a recognised token, such as `SSLVerifyIssuer onn`, being read as off. It now stops startup, in `appweb.conf` and in JSON.
- **High**: Fixed the handler and interpreter being chosen from the last path segment while the file executed was an earlier dotted segment, so `/uploads/img.jpg/x.php` ran `img.jpg` as a PHP script. Fixed extra path after a CGI or FastCGI script bypassing an exact-match route that guarded the script. The script is now found once, the handler is chosen from it and the guard is checked against it; a script whose extension the route does not map receives 404.
- **High**: Fixed a route capture being rescanned for `${...}` tokens, which allowed path traversal through `Alias` and sent request headers to other origins. Captures are copied literally, and a mapped file outside the route's documents receives 400.
- **Medium**: Fixed a `RequestHeader` route condition being satisfied when the header was absent, a route `Prefix` matching across a path-segment boundary, a nested `Require user` adding to the enclosing route's user list where it should replace it, and a JSON `auth.require.users` array being ignored. Fixed a `Deny`, `Allow` or `Require secure` written after `AuthType`, including on a form login route, being evaluated after the password, so a denied client could test credentials; address and transport conditions now run first.
- **Medium**: Fixed unanchored pattern consumers (`Condition match`, `Param`, `RequestHeader`, and a `ServerName` pattern) dropping a leading `^` and ignoring `$` in an alternation, so `^(alice|bob)$` matched `malice`. Anchors are honoured, and these patterns now match case-sensitively, as with PCRE2.
- **Medium**: Fixed regular-expression route patterns folding case by the build platform rather than by the case sensitivity of the route's `Documents` volume, and fixed Unicode composed and decomposed spellings, or non-ASCII case variants, of a protected path missing their route on a case- or normalization-insensitive volume. A path component must now match the stored spelling or the request receives 404, and malformed UTF-8 in a path receives 400.
- **Medium**: Fixed a redirect to the login page being overwritten by a route `Target` that writes a response, which served protected content to an unauthenticated client.
- **Medium**: Fixed the sensitive-file deny list (version control, editor backup and environment files) being checked against the request path rather than the file actually served, and an `Alias` prefix without a trailing slash matching across a path segment, so `/doc` matched `/docs.bak`.
- **Medium**: Fixed a configuration block left open at the end of a file, such as a `<Route>` with no `</Route>`, being dropped with the authentication it declared while the server started and served its URIs from the enclosing route. An unclosed block now stops startup, in the main configuration and in an included file.
- **Medium**: Fixed a configuration block left unbalanced by `<else>` or `</if>`, a misspelled `<if>` condition that evaluated false with no diagnostic, an `<else>` inside a false `<if>` that never ran, and a nested `<if>` inside a disabled block that re-enabled parsing. Each is now correct or a configuration error.

### TLS and mutual TLS

- **High**: Fixed `SSLVerifyClient` accepting any self-signed or untrusted client certificate, because a server did not verify the client certificate's issuer by default. Requiring a client certificate now verifies it against the configured CA unless `SSLVerifyIssuer off` is set. The commented mutual-TLS example in the shipped `appweb.conf` therefore now authenticates clients as written.
- **High**: Fixed a client reaching a virtual host whose client-certificate requirement was never applied, by sending SNI for one host and a `Host` header for another. A request whose `Host` selects a virtual host with a different TLS policy from the SNI host now receives 421 Misdirected Request, on OpenSSL, MbedTLS and HTTP/2.
- **High**: Fixed `SSLVerifyClient` and the other server SSL directives being accepted inside a `Route` and never enforced, because the TLS handshake applies only the host's policy. They are now a configuration error. Fixed an unknown `SSLVerifyClient` value, such as `required`, yielding an OpenSSL listener that served clients with no certificate. An unknown value now stops startup, and any verification mode other than `optional` requires the certificate.
- **High**: Fixed MbedTLS sharing one session cache and ticket key across every TLS configuration, so a session from an endpoint without client certificates could be resumed on one that requires them. Each configuration now has its own.
- **Medium**: Raised the build-time floors: OpenSSL 3.0 and MbedTLS 3.6.1 are now the minimum supported versions, and an older release is a compile error unless the integrator defines an explicit end-of-life override for a vendor-maintained branch. The default protocol floor is TLS 1.2, and renegotiation is off by default.
- **Medium**: OpenSSL TLS 1.2 now uses Appweb's default cipher list rather than OpenSSL's, which had included suites without forward secrecy. MbedTLS now honours `SSLProtocol`, `SSLVerifyDepth`, a forward-secret default cipher list, revocation alongside an untrusted issuer, and revocation-bounded session resumption. A cipher list that selects NULL, anonymous, export or low suites, or embeds `@SECLEVEL=0`, stops startup.
- **Medium**: After SNI selected a virtual host, only its certificate was applied; its verification mode, depth, protocols and options now apply as well. OpenSSL now loads intermediate certificates from the chain file and accepts EC keys. `${ssl:...}` certificate fields used in `Condition` and header rules are escaped, so one subject attribute cannot forge another.
- **Low**: OpenSSL sets an explicit key exchange group list instead of using the library and `openssl.cnf` defaults. With OpenSSL 3.5 or later the hybrid post-quantum group X25519MLKEM768 is preferred, protecting recorded traffic against later decryption by a quantum computer. Finite-field groups, which let a client make the server do an expensive 8192-bit exponentiation per handshake, are no longer accepted. Build with `ME_MPR_SSL_GROUPS` to change the list.
- **Low**: MbedTLS limits key exchange to X25519, P-256 and P-384. It had accepted the finite-field groups, so a client could choose ffdhe8192 and cost the server about half a second of CPU per handshake.
- **High**: Fixed a `<ProxyConfig>` block editing the TLS configuration of its host's listener in place, so the client-side SSL directives written for the proxy changed the server's own TLS policy. The proxy now has its own TLS configuration, and a `</ProxyConfig>` that closes no `<ProxyConfig>` stops startup.
- **Medium**: Fixed a host-level SSL directive written after a `<VirtualHost>` that names its own certificate applying to the enclosing host only, with no diagnostic. It now stops startup and names the order to use. `SSLVerifyDepth` accepts 0 to 100, `SSLProtocol` rejects an unknown token and a set with neither TLS 1.2 nor TLS 1.3, `SSLEngine` inside a `Route` stops startup, and with MbedTLS `SSLEngine`, `SSLCACertificatePath` and the JSON `http.ssl.authority.path` stop startup where they were ignored.
- **Medium**: Fixed an OpenSSL server that verifies client certificates with no configured CA trusting the system root store and the `SSL_CERT_FILE` environment. Such a configuration now stops startup. Fixed OpenSSL TLS 1.3 session resumption being accepted before SNI selected the virtual host. With MbedTLS and a revocation list configured, a certificate whose issuer has no loaded list is rejected, as with OpenSSL. TLS 1.1 is disabled on OpenSSL as it is on MbedTLS.
- **Low**: A TLS connection closed without `close_notify` no longer completes a close-delimited body, which had been accepted short.
- **Low**: TLS private keys are loaded before the privilege drop, so a key may be readable by root only, and a TLS configuration that cannot load stops startup. This includes, with MbedTLS, a certificate and private key that do not match, which had started a listener that failed every handshake.

### Authentication and sessions

- **High**: Fixed a BF2 password hash with a long salt ignoring the password. New BF2 hashes default to 16384 rounds, and `authpass` gains `--rounds`.
- **Medium**: Fixed a session created by a login in one realm also authenticating the same user name on other routes, realms and virtual hosts. Sessions are bound to the realm, user store and credential that verified them, and changing a password revokes that user's sessions.
- **Medium**: Fixed the Digest nonce-count replay store being emptied when the cache pruned its excess, which let a captured credential be replayed. Fixed the Digest nonce counter not being thread-safe.
- **Medium**: On XSRF-protected routes the token was checked only after a form login had created a session. It is now verified first, form credentials are accepted only from a POST body, and form logout accepts POST only.
- **Medium**: Fixed session table exhaustion locking out logins, and fixed a logout being undone by a concurrent request on the same session.
- **Medium**: The session cookie is host-only and `SameSite=Lax` by default, a session is bound to the client address it was created from, a credential with no colon is no longer accepted, and Basic authentication no longer reveals by timing whether a user name exists.
- **Medium**: Fixed the Digest nonce-count record being written before the response was verified, and one nonce having unlimited spellings, each with its own record. The nonce-count store and the server caches are now bounded when an entry is written, not only when they are pruned.
- **Medium**: Fixed a realm that mixes BF1 and BF2 hashes, or BF2 hashes of different rounds, revealing by timing which user names exist. An unknown user is charged the realm's costliest hash.
- **Medium**: Fixed a route's `LimitSessions` being compared with the server-wide session table, and session eviction moving the lockout onto other users. Sessions are bounded per route, and eviction takes the least recently used session of the client holding the most.
- **Low**: Fixed `Require role` or `Require ability` naming nothing, or a role with no abilities, admitting every authenticated user; `Require` under `AuthType app` being accepted with nothing to enforce it; and an unrecognised `SessionCookie` attribute value being read as the default. Each now stops startup. A nameless cookie can no longer hide the session cookie, and a response to an authenticated request that sets the session cookie is marked private.
- **Low**: `SessionCookie secure=true` (JSON `http.auth.session.secure`) lets a route behind a TLS-terminating front proxy issue `Secure` session and XSRF cookies and keep `SameSite=None`.
- **Low**: The `Authorization` scheme must match the route's authentication type, and CGI `AUTH_TYPE` is set only for an authenticated request. PAM authentication now runs the account check, so an expired or locked account cannot log in. Route `SessionTimeout` and `LimitSessions` apply to sessions created while routing.
- **Low**: The `http` client sends `--user` credentials only to the origin it was given, not to a redirect target on another origin or from HTTPS to HTTP, and it answers Digest challenges without extra options.

### Request framing and HTTP/2

- **High**: Fixed a chunk-size line accepting a bare CR as its terminator, a request-smuggling desynchronization behind a proxy. The request line and header block are parsed strictly: tab or multiple spaces as delimiters, an unbounded blank-line prologue, NUL bytes, and an absolute-form authority overridden by `Host` now receive an error response.
- **High**: Fixed a use-after-free reachable without authentication by any `Range` request carrying `If-Range`.
- **High**: Fixed one unauthenticated connection growing its input buffer to `LimitMemory` before the protocol was identified, which with `MemoryPolicy restart` stopped the server. Such input is now capped at `LimitRequestHeader`.
- **High**: Fixed a chunk-size line of unbounded length growing memory until the server exited; a line longer than `LimitRequestHeader` receives 413. Fixed HTTP/2 PING and SETTINGS acknowledgements queuing without bound for a peer that does not read, so one connection could exhaust memory.
- **High**: Fixed an `Accept-Language` header with thousands of tags exhausting the worker stack and crashing the server, and JSON request parameters being allocated in full, twice, before any count applied, so twenty requests could exceed the shipped `LimitMemory`. Repeated, empty and reserved form names now count toward `LimitRequestFormCount`, multipart text fields count toward `LimitRequestForm`, and a per-route `LimitRequestFormCount` applies to query and urlencoded parameters.
- **High**: Fixed a TLS client that abandons a large static download crashing the server.
- **Medium**: Fixed a header section ending at a line that begins with a bare CR, bytes pipelined after a final chunk running as a request, HTTP/2 trailers being merged into the request headers after routing, and an HTTP/1.0 POST or PUT without `Content-Length` being read until the client closed. Such a request now has an empty body.
- **Medium**: HTTP/2 frame and stream fixes: an empty padded DATA frame added a byte the client did not send; padding was left out of flow control, which stalled padded uploads; END_STREAM was taken from frames that carry no such flag; a reset for a closed stream was answered with a reset; `:method` was upper-cased; `expect: 100-continue` wrote HTTP/1 text on the connection; and an error document over HTTP/2 stalled every later stream on the connection.
- **Medium**: Fixed HEAD, 204 and 304 responses from CGI, FastCGI and the proxy carrying the program's body, and HTTP/1.0 responses of unknown length declaring `Content-Length: 0`. `RequestParseTimeout` now applies, and WebSocket PONG replies stop while output is unsent, so a non-reading peer no longer grows the output queue without bound.
- **Medium**: HTTP/2 fixes: a request body shorter than its declared length was accepted and passed to CGI and FastCGI; NUL in a header value truncated it; connection-specific header fields and malformed names were accepted; HPACK integer, window-size and stream-id overflows; an oversize response header desynchronized the peer; and a malicious HTTP/2 server could crash Appweb's HTTP/2 client.
- **Medium**: Keep-alive reuse checked the next request against the previous request's route limits, host and trace settings. Each request now starts from its own.
- **Medium**: The method-override header and parameter bypassed request-line validation; they are validated, and `-http-method-` is read only from a form body. A client `Keep-Alive: max=` can no longer reset `LimitKeepAlive`. Only WebSocket version 13 is accepted.
- **Medium**: Fixed the WebSocket handshake never checking `Origin`, which allowed cross-site WebSocket hijacking. A browser handshake from another origin now receives 403 unless the route lists it with the new `WebSocketsOrigin` directive.
- **Low**: Fixed an HTTP/2 stream rejected before header decoding leaving the HPACK table out of step for every later request on the connection. Reported privately by Jeppe Weikop, whom the manufacturer thanks.

### Response generation and caching

- **Medium**: Fixed the server response cache (`Cache server=`) storing private, `no-store` and `no-cache` responses, responses that vary on headers outside its key, responses to unverified credentials and partial responses, and keying entries without the host, so one request with a chosen `Host` could poison an entry for every client. Only storable 200 responses are now cached, keyed by host.
- **Medium**: Fixed stored cross-site scripting in directory listings, an unescaped link in redirect bodies, response headers and backend or CGI header values being expanded as `${}` templates, and multipart range boundaries derived from memory addresses. Static files of unknown type are served as `application/octet-stream`.
- **Medium**: Fixed range, PUT and conditional-request handling: off-by-one range boundaries, an unbounded range count (new `LimitRanges`), `If-Range` semantics, and repeated part headers in multi-range responses. A short or aborted PUT deleted or truncated the existing file; a PUT that replaces a whole file is now written to a staged copy and renamed into place, and a PUT target must be a regular file reached without following a symbolic link. `If-Match`, `If-None-Match` and `If-Unmodified-Since` are evaluated for PUT and DELETE, and a failed precondition receives 412.
- **Medium**: Fixed `Cache server=` with no `methods=` storing responses to POST, PUT, DELETE and PATCH and replaying them to other requests; only GET and HEAD are cached unless methods are named. Fixed the cache key reducing `Accept-Encoding` to gzip, so a `br` or `zstd` body reached clients that did not accept it; a `Range` request served from the cache being framed as the whole body; a stored body that filled its buffer exactly over-reading the heap; and `?a=1%26b%3D2` and `?a=1&b=2` sharing one entry.
- **Medium**: Fixed a ranged GET of a static file reading the whole file, so a one-byte range of a large document cost a full read.
- **Medium**: Fixed an `ErrorDocument` being fetched with the failing request's method, so a failing DELETE or PUT deleted or overwrote the error document. It is fetched with GET, or HEAD for a HEAD request. Fixed a header value or `ErrorDocument` target with an unterminated `${` token sending heap bytes to the client.
- **Low**: PUT and DELETE under `Map compressed` act on the named document, not its compressed variant. An HTTP/2 PUT to the file handler, which received 400 whatever its body, now works. The directory handler decides redirects and listings from the canonical path. C1 control bytes are escaped in every trace format, and a request with a rejected request line is logged with the bytes it sent.
- **Low**: `Cache client=` headers are decided from the final response, and `Vary` is set correctly for restricted CORS origins and compressed responses. ETags are quoted and change when content changes.

### CGI, FastCGI and reverse proxy

- **Critical (Windows)**: Fixed a `.bat` or `.cmd` CGI program running under an implicit `cmd.exe` with client-controlled ISINDEX arguments, which allowed unauthenticated remote command execution wherever a batch CGI was deployed. Arguments containing `cmd.exe` metacharacters are now rejected for batch programs.
- **High**: Fixed CGI ISINDEX argument injection: a query term beginning with `-` could pass options to an interpreter, the shape of CVE-2012-1823. Such a term now receives 400, and the terms follow an end-of-options marker.
- **High**: Fixed the reverse proxy forwarding the raw request target while routing and authentication had used the normalized path, so `/app/admin/../public` could reach a protected backend path. It now forwards the normalized path.
- **High**: Fixed a WebSocket upgrade through the proxy opening the tunnel before the backend accepted it, letting a client send unrouted, unauthenticated requests to the backend.
- **Medium**: Fixed a WebSocket tunnelled through the proxy relaying nothing the backend sent after its 101 response. The HTTP client ended the response at the 101 instead of opening the tunnel.
- **High**: Fixed a forked child returning into the server as a second copy when a proxy or FastCGI `launch=` program could not be executed, and fixed a failed fork leading the server to signal every process the server account may signal.
- **High**: Fixed a chunked or HTTP/2 request body of undeclared length to a CGI or FastCGI route being held in memory until complete, bounded only by `LimitRequestBody`, so one unauthenticated request could exhaust `LimitMemory`. Such a body is now held only up to `LimitRequestForm`; a larger one receives 411 and must declare its `Content-Length`.
- **High**: Fixed FastCGI record lengths being truncated to 16 bits, so more than 64 KiB of parameters or body was parsed by the backend as attacker-controlled records.
- **Medium**: Fixed the reverse proxy crashing the server when a client went on sending a request body or tunnel data after the backend had finished its response, and when a pooled backend connection that the backend had closed was handed to a new request at the same moment.
- **Medium**: Fixed a WebSocket upgrade through the proxy being tunnelled from any `Origin`. The proxy applies the same `Origin` check as a local WebSocket route.
- **Medium**: Fixed a backend `101 Switching Protocols` answer to an upgrade other than WebSocket being relayed and its connection returned to the pool, where the next client's request was written into that tunnel. Such a response now receives 502 and the backend connection is closed. `Upgrade: WebSocket` is matched without regard to case.
- **Medium**: Fixed a FastCGI request for a document the server refuses (a sensitive file, or a path spelling refused on a case-insensitive file system) being forwarded to the application although the client received 404.
- **Medium**: Fixed a launched FastCGI or proxy program starting with standard output and error closed, so its first socket took one of those descriptors and its diagnostics were written into a backend connection. Unused standard descriptors are now `/dev/null`.
- **Medium**: Fixed a FastCGI request being released while the event that reports its application's exit was still queued, which could crash the server when an application exited as a request completed.
- **Medium**: Fixed `LimitProcesses` counting CGI processes per client address, so clients at several addresses could each run the limit, and refusing the directive in a build without the defense module. It is now one server-wide count in every build.
- **Medium**: Fixed a FastCGI or proxy backend that refuses connections holding a worker thread for up to 10 seconds per request, so a few requests stalled the whole server. Only a launched backend that is still starting is waited for. `FastConnect` with neither a port nor `launch` is a configuration error, and the sample configuration launches its PHP interpreter.
- **Medium**: Fixed `ScriptAlias` naming a handler that is not in the build, or is misspelt, starting the server and serving script source through the file handler. Startup now stops.
- **Medium**: Fixed a client parameter setting the upload variables the server synthesizes for CGI, FastCGI and handlers (`FILE_*`, `UPLOAD_DIR`), which let a client point a program at an arbitrary server path. Client parameters with these names are discarded.
- **Medium**: CGI and FastCGI response parsing shares one parser: a program's status line is honoured, a status outside 200-599 or a header name that is not a token receives 502, header names with white space before the colon no longer bypass `Content-Length` and `Transfer-Encoding` validation, and a header block split across FastCGI records is reassembled.
- **Medium**: FastCGI rejects malformed records with 502, zeroes record padding, and reuses a backend connection only after the application has completed its request. A failed FastCGI or proxy open no longer leaks its application slot.
- **Medium**: CGI programs receive a minimal environment (the CGI variables plus `PATH`, `TZ`, `LANG`, `LC_ALL` and the Windows system variables), run in their own process group, and have inherited descriptors closed. Their standard error is logged rather than sent to the client. A program that ignores SIGTERM is killed after a grace period.
- **Medium**: The proxy drops client-supplied forwarding headers (`Forwarded`, the `X-Forwarded-*` family, `X-Original-URL`, `X-Rewrite-URL`, `Front-End-Https`, `X-Url-Scheme`, and any header name containing an underscore, which a backend may fold into the same variable as the hyphenated name) and sets its own `X-Forwarded-For`, `X-Forwarded-Proto`, `X-Real-IP` and `X-Client`; strips hop-by-hop headers in both directions; and on a route where Appweb authenticates the client, forwards neither the `Authorization` header nor Appweb's session cookie. When it ends a backend response it answers 502 rather than leaving the client waiting.
- **Medium**: Fixed request header names containing an underscore (`X_Forwarded_For`) being exported to CGI and FastCGI as the same `HTTP_` variable as the hyphenated name, so a client could override a value a program takes for a trusted one. Such headers are no longer passed to CGI or FastCGI.
- **Medium**: Fixed a client that sends its request body slowly holding a FastCGI application, a proxy backend or a CGI process slot for the life of its connection, so with the default `FastConnect max=1` one connection denied the route to everyone. A body within `LimitRequestForm` is now received in full before the slot is taken. FastCGI and proxy backend acquisition no longer blocks a worker thread: a request that must wait is parked until a backend is free or its `wait=` deadline passes, and `ProxyConnect` gains `wait=`.
- **Medium**: Fixed an empty `CgiPrefix`, or one that forms a server variable name such as `REMOTE_`, letting a request parameter forge `REMOTE_USER` and other server CGI variables. Such a prefix now stops startup. Fixed distinct parameter names that become one CGI variable name (`a-b` and `A_B`) letting a program read a value the server's own parameter view did not hold; such a request receives 400.
- **Medium**: Fixed Appweb's session cookie reaching CGI, FastCGI and proxy backends on routes without an `AuthType`, where it is the bearer token of sessions authenticated by other routes. The cookie is withheld wherever its value names a session of this server.
- **Medium**: Fixed the proxy leaving the client waiting until its inactivity timeout when a backend ended a response by closing its connection, relaying a backend that closed a reused connection without answering as status 0, which tore down an HTTP/2 client connection, and losing a response when a worker reused its backend connection early. Such a backend now ends the client's response or receives 502.
- **Medium (Windows)**: Fixed a CGI request body larger than the pipe buffer blocking a worker thread until a program that did not read its input exited.
- **Medium (VxWorks)**: Fixed CGI pipe cleanup deleting another request's pipe or the default I/O device, and a CGI file whose name is not a kernel symbol leaving a module loaded per request.
- **Low**: Fixed a FastCGI abort being sent as end of input, a finished FastCGI request re-arming a pooled socket, and a multipart POST being described to a FastCGI application as multipart while its input carried the rewritten form. `ProxyConnect ... http2` in a build without HTTP/2 stops startup. A JSON configuration that names no handlers answers 404 for script extensions where it served script source.
- **Low**: Hop-by-hop request headers are not exported to CGI or FastCGI as `HTTP_` variables, a chunked request gets `CONTENT_LENGTH`, gateway traces redact credentials, and an `Action`-mapped CGI script receives `REDIRECT_STATUS=200`.
- **Low**: Fixed a `Location` returned by a CGI or FastCGI program being expanded as a template, so a program that copied request data into `Location` disclosed the server's document, home and binary paths. The value is used as given, with characters not permitted in a URI percent-encoded.
- **Low**: Fixed a FastCGI interpreter named by `launch=` or `Action` receiving the file name of the request that launched it as an argument for its whole life. The interpreter is started with no arguments.
- **Low**: Fixed a FastCGI or proxy application's exit failing the next request on a reused keep-alive connection, and a failed launch `fork()` leaving a child reaper that could take another child's exit status.

### Uploads and files

- **Medium**: Upload temporary files are private, unpredictable and created exclusively, and staged files are deleted for a refused, failed or aborted upload whatever `UploadAutoDelete` says. Upload file names are restricted to a portable, shell-safe set, with Windows device and 8.3 names rejected on every platform. The multipart parser was rewritten at its boundaries: boundary parsing, per-part state, a part count limit (new `LimitUploadParts`), oversize fields and part headers (now 413), and a body that ends inside a part (now 400).
- **Medium**: The shipped configurations no longer define an unauthenticated upload route; the example is commented and requires authentication and TLS.
- **Low (Windows)**: Windows 8.3 short names and device names with trailing spaces (`CON .txt`) no longer reach the file system through a request path or PUT target.

### Server process, logging and runtime

- **Medium**: Fixed `http.server.account` in a JSON configuration taking the group from the `user` value and ignoring a failed lookup. It reads `group`, and an unknown user or group stops startup.
- **Medium**: `--chroot` and the `Chroot` directive enter the jail and then change to its root, so the working directory cannot be left outside it, and both stop startup when the effective account is root. The startup checks for a setuid binary, a writable binary or a writable server home stop the server instead of logging. The configuration file is searched for in the server home and then beside the executable, and the file chosen is logged.
- **Medium**: Credentials, session identifiers and XSRF tokens are redacted from every trace, including packet dumps, the common log formatter and TRACE responses. Log and trace files are created mode 0600 without following symbolic links, a trace log is capped without `backup=`, request-derived values cannot forge trace fields, records identify the client, connection and stream, core dumps are disabled by default, and the operator's umask is honoured.
- **Medium**: Directives that depend on a compiled-out feature are a configuration error rather than silently ignored: `Monitor`, `Defense`, `LimitClients` and `LimitRequestsPerClient` without the defense module, `Cache` without caching (in `appweb.conf` and JSON), and Basic or form authentication and `Redirect secure` in a build without TLS. `LimitFrame` now sets the HTTP/2 maximum frame size.
- **Medium**: Fixed a build without the defense module dropping the per-client connection cap. `LimitConnectionsPerClient` and its default of 20 connections per client address now apply in every build. Fixed the client address table being read and written without its lock across threads, the `delay` remedy spinning the dispatcher for the whole delay, `SUPPRESS` having no effect, and a `Defense` whose remedy is unknown being accepted and doing nothing; it now stops startup.
- **Medium**: Fixed a configuration without `Documents` serving the directory the server was started from, including the configuration file, the authentication file, the TLS private key and the logs. A route that serves documents with no `Documents` directory now stops startup. Fixed a launched FastCGI application given a port and no address (`FastConnect :9000 launch=...`) listening on every interface; this now stops startup.
- **Low**: Fixed log size caps lapsing when rotation failed, and a `Chroot` written after `ErrorLog` or `TraceLog` leaving the log at a path outside the jail, which stopped its rotation. `LimitMemory`, `LimitCache` and the log and trace `size=` values stop startup when they do not fit the platform's word size. `MemoryPolicy restart` exits for a supervisor on every platform, VxWorks included. An accepted connection whose socket events fail to register is closed, where it had been held open indefinitely.
- **Medium**: The shipped configurations set `MemoryPolicy continue`. Exceeding `LimitMemory` prunes the response cache and refuses new requests with 503 until memory use falls, where `restart` exited the server on the first overshoot and dropped every connection.
- **Medium**: Lingering-close connections count against `LimitConnections` and `LimitConnectionsPerClient`, the listener backs off when descriptors run out, and an error response is no longer lost to a TCP reset when client input is unread.
- **High**: Hardened the MPR runtime: the `%n` format directive is removed; buffer, allocator and base64 overflows, select notifier out-of-bounds writes, date and number parsing overflows, and an XML nesting stack exhaustion are fixed; `mprRandom()` draws from the system random source on every platform.
- **Low**: The sample configurations name placeholder certificate paths instead of the bundled development certificates, whose private keys ship in the archive. The example credential files and the unused `future.json` and `rom.files` are removed from `src/server`, and its `install.conf` listens on the loopback interface only.
- **Low**: `watchdog` reads the whole process id from its pid file before signalling, and does not follow a symbolic link when writing the pid file as root.
- **Low (Windows)**: The service binary path is quoted and `watchdog --account` installs it under a less privileged account; `UserAccount` and `GroupAccount` warn that they have no effect on Windows; command pipes are anonymous; modules load by absolute path without the current directory in the DLL search; argument quoting handles tabs.
- **Low (VxWorks)**: `_exit()` ends the task, symbolic links are detected so `FollowSymlinks off` holds, and task timeouts, name resolution failures and `ftruncate` behave as documented.

## Supply Chain

- The vendored HTTP, MPR, osdep, certs, watchdog and makerom modules are pinned to exact versions, and every vendored file is recorded with its SHA-256 and the module version it came from. Each module version names one content: http 9.3.11, mpr 9.3.10, osdep 1.2.4, certs 1.3.4, watchdog 1.0.2 and makerom 1.0.1.
- The SBOM shipped in the commercial source distribution as `doc/sbom.json` is the one validated against the source tree when the archive is built: its component versions, pins, hashes and licences are checked, and packaging fails if they disagree. The 9.2.0 SBOM recorded the test runner at a version one patch newer than the release resolved; it described a development-only component and is left as published.
- The bundled root certificate list is refreshed (Mozilla, 2026-09-25). TLS clients, including the `http` utility and proxy backends, now trust the platform store by default and fall back to the bundled list.

## Build

- The project files set the hardening flags themselves. Linux and FreeBSD: `-fstack-protector-strong`, `-fstack-clash-protection`, `-D_FORTIFY_SOURCE=3` (glibc before 2.34 treats it as 2), position-independent executables (premake `--no-pie` for MMU-less targets), `-z relro -z now` and `-z noexecstack`. Windows: `/GS`, `/DYNAMICBASE`, `/NXCOMPAT`, `/HIGHENTROPYVA`, `/CETCOMPAT` and Control Flow Guard, including in the debug configuration, which now uses `/Zi` without incremental linking. CET (`-fcf-protection`) and branch protection (`-mbranch-protection`) are not requested because the Unix projects are per operating system, not per architecture; add them for your target if your toolchain supports them. `-fstack-clash-protection` needs GCC 8 or Clang 11; remove it from `projects/premake5.lua` for an older cross toolchain.
- The warning set adds `-Wformat-nonliteral` and `-Wpointer-arith`, and on GCC `-Wduplicated-branches` and `-Wduplicated-cond`. Format-string and implicit-declaration warnings fail the build, and the build is warning-free on macOS clang, Linux GCC and Windows MSVC.
- Optional features are compiled out when the projects are generated: `premake5 --without=cgi,proxy gmake` (the list is `cgi`, `fast`, `proxy`, `basic`, `cache`, `defense`, `digest`, `dir`, `http2`, `pam`, `sendfile`, `upload`, `websockets`). The generated makefiles hard-code every feature define, so setting `ME_COM_CGI=0` or similar in the environment of `make` has no effect. The unused `ME_HTTP_CMD` flag is removed.
- `<if PAM>` is true only where the PAM user store is compiled in, so it is false on Linux, FreeBSD and Windows builds.
- The test configuration keeps its symbols, so sanitizer reports from it can be resolved. On Windows, `make.bat` with no argument now builds the release configuration, as `make` does on Unix.
- The test handlers are no longer compiled into default binaries; only the test configuration carries them.
- macOS release binaries are stripped of local symbols, as the Linux and FreeBSD release binaries are. The source builds warning-free with `-Werror` under GCC 15 and glibc 2.43.

## Bug Fixes

- `AddType` never registered its type, so every `AddType` was a no-op and an `Action` keyed on that type never ran. Fixed.
- CGI standard input could close before all upload or form data was written, losing fields under load.
- A response written from an `httpCreateEvent()` callback on a foreign thread was not transmitted.
- The `http` client wrote diagnostics to standard output, corrupting the body for scripts. They go to standard error.
- The HTTP/2 client hung after sending GOAWAY, accepted a body shorter than its declared length and could not handle interim 1xx responses.
- Per-route `LimitRequestForm` and `LimitRequestBody` were not applied to buffered form and JSON requests, and `LimitRequestForm` now applies to JSON bodies.
- `Reset pipeline` left inherited handlers on a nested route, and child routes lost `WebSocketsProtocol` and the ping period.
- `Require secure` with an age and subdomains produced a wrong HSTS max-age.
- The sample `CrossOrigin` example used a combination the parser rejects, and the shipped `formatter=common` access log example produced no output. Both are corrected.
- Garbage collector defects that could free reachable memory under load, and a wait handler re-armed after removal, are fixed.
- A FastCGI `Location` response forwarded the application's body after the redirect page, which a keep-alive client read as the next response.
- A FastCGI `multiplex=1` application could be given a second request while still serving one. A safe request whose application exited without answering is retried on another application, and dead pooled connections are skipped.
- A redirect to an absolute URI on another host was given this server's port, and a bare `https://host` target inherited the request path.
- `--home` left the default route at the launch directory, so certificate paths and the Windows startup permission check used the wrong directory.
- A thread resuming from a yield could wait indefinitely under back-to-back collections, parked requests waited for the next event-loop wake when a worker yielded, and a lingering socket closed by another thread could be re-armed.

## EU Cyber Resilience Act

The commercial Appweb source distribution carries the CRA conformity documents for this release: the EU Declaration of Conformity, the user information and the software bill of materials. The open source release in the public GitHub repository carries none of them. A manufacturer that integrates the open source release into a product placed on the EU market is responsible for that product's conformity with the Cyber Resilience Act. Contact [sales@embedthis.com](mailto:sales@embedthis.com) for the commercial product.

## Compatibility

### Breaking Changes

- **Configurations that now stop startup.** Each of these previously started and did not do what it said: a `Route`, `Param` or `RequestHeader` pattern the build cannot compile (anchored alternations such as `^a|b` now need PCRE2); a `Require` with no authentication type in scope, including under `AuthType none`; an unknown `<if>` condition or an unbalanced `<else>` or `</if>`; a block closer that does not match its opener; an `Include` that matches no file, or a JSON include that is unreadable or malformed; an access control written after a nested block that copied the enclosing route; a host-level SSL directive written after a `<VirtualHost>` that names its own certificate; a boolean value that is not `on`, `off` or a synonym; an unknown `SessionCookie`, `SSLProtocol` or `Defense` remedy value, or an `SSLVerifyDepth` outside 0 to 100; a `Require role` or `Require ability` naming nothing, or any `Require` under `AuthType app`; a route that serves documents with no `Documents` directory; a `FastConnect` with `launch` and no address; a `CgiPrefix` that is empty or forms a server variable name; `Monitor`, `Defense`, `LimitClients`, `LimitRequestsPerClient` or `Cache` in a build without that feature; Basic or form authentication or `Redirect secure` in a build without TLS; a cipher list selecting insecure suites; an unknown `http.server.account` user or group in a JSON configuration; a TLS configuration that cannot load; a setuid or writable server binary or a writable server home; `--chroot` or `Chroot` with a root account; a `ScriptAlias` whose handler is not in the build; and a `FastConnect` with neither a port nor `launch`.

  *Migration:* the error names the directive, route or pattern. Fix the configuration rather than suppress the error: a server that started before the change was not enforcing it.

- **TLS library floors.** OpenSSL 3.0 and MbedTLS 3.6.1 are the minimum versions. Define the documented end-of-life override only for a branch your vendor still patches.

- **Client certificates are verified by default.** `SSLVerifyClient` now implies issuer verification. Set `SSLVerifyIssuer off` only if you deliberately accept self-signed client certificates.

- **Prior-knowledge HTTP/2 over cleartext (h2c) is off by default.** Enable it per server with `Http2Cleartext on`. HTTP/2 over TLS is unchanged.

- **A configuration block left unclosed at the end of a file stops startup.** In 9.2.0 it was logged as "Unclosed directives" and dropped.

- **The `http` client verifies the server certificate by default.** Scripts that call `http` against a server with a self-signed or private-CA certificate must pass that CA with `--ca`. `--noverify` disables verification; do not combine it with `--user` or `--password`.

- **`Allow`, `Deny` and `Order` follow Apache ordering semantics for single addresses.** `Order Allow,Deny` with only `Deny` lines denies everyone, and `all` is honoured. A network range, prefix or host name stops startup. Review IP rules that appeared to work only because nothing was enforced.

- **Sessions from 9.2.0 are not recognised.** Users log in again after the upgrade, and again when their client address changes.

- **ESP remains a separate add-on**, as in 9.2.0.

### Behavior Changes

- A guarded route answers 405 with `Allow` for a method outside its `Methods` list, and `Require secure` answers 403 over HTTP.
- A request whose `Host` selects a virtual host with a different TLS policy from the SNI host receives 421.
- A WebSocket handshake whose `Origin` is not the request's own scheme, host and port receives 403. A handshake with no `Origin` (a non-browser client) is accepted. `WebSocketsOrigin origin[,origin...]` lists the permitted origins for a route and its children, replacing the same-origin default, and `WebSocketsOrigin *` admits any. Behind a TLS-terminating proxy the default compares against `http://`, so list the `https://` origin. A WebSocket upgrade forwarded by the proxy handler is checked the same way.
- `Condition match`, `Param`, `RequestHeader` and `ServerName` patterns are case-sensitive.
- Malformed UTF-8 in a request path, a double-encoded path, a decoded control character, an invalid method override and a CGI ISINDEX term beginning with `-` receive 400. `+` in a path is literal.
- A short HTTP/2 request body, a header field not permitted in HTTP/2, a chunk-size line ended by a bare CR and an unmasked client WebSocket frame are protocol errors.
- More than 16 ranges, or more than 512 upload parts, receive an error by default (`LimitRanges`, `LimitUploadParts`). An upload file name outside the portable set receives 400.
- Version control, editor backup and environment files under the document root receive 404, and are hidden from directory listings, unless `ServeSensitiveFiles on` is set.
- Static files of unknown type are `application/octet-stream`. Without `CanonicalName`, a local redirect sends a relative `Location`.
- The server response cache starts cold after the upgrade and stores only 200 responses, keyed by host.
- A PUT that replaces a whole file writes a staged copy and renames it; a ranged PUT still updates the file in place. A failed precondition receives 412, and a range that starts past the end of the file receives 416.
- Client parameters named `FILE_*` or `UPLOAD_DIR` are discarded.
- CGI programs receive a minimal environment and their standard error is logged. A CGI or FastCGI response with a header name that is not a token, or a status outside 200-599, receives 502.
- A `Location` from a CGI or FastCGI program is not expanded as a template; `${...}` and a leading `~` are sent as written.
- `LimitProcesses` bounds CGI processes across the whole server, not per client address, and is accepted in every build.
- A backend `101` to a proxied request that is not a WebSocket upgrade receives 502.
- A CGI, FastCGI or proxied request body within `LimitRequestForm` is received in full before the program starts or the backend is chosen; a larger body is streamed as before.
- A request whose parameter names become the same CGI variable name (`a-b` and `A_B`) receives 400 on CGI and FastCGI routes.
- Appweb's session cookie is withheld from CGI, FastCGI and proxy backends wherever its value names a session of this server.
- An `ErrorDocument` is fetched with GET, or HEAD for a HEAD request.
- `Cache server=` with no `methods=` caches GET and HEAD only.
- An HTTP/1.0 POST or PUT without `Content-Length` has an empty body.
- In a realm with BF hashes of different rounds, every login is charged the costliest hash.
- `CgiPrefix` and `CgiEscape` are accepted in every build, so a FastCGI-only build can set the variable prefix.
- `src/server/install.conf` no longer listens on port 80 on every interface.
- Log and trace files are created mode 0600, core dumps are off, and the umask is the operator's.
- The configuration file is searched for in the server home, then beside the executable. In a build that defines no fixed server root the server home is the current directory, so start the server with an absolute `--config` path.
- `LimitFiles` in the shipped configuration is 256 and never raises the hard limit.
- BF2 hashes created by `authpass` default to 16384 rounds; existing hashes keep their rounds.
- TLS clients trust the platform certificate store by default.
- A TLS peer that offers only finite-field key exchange groups (ffdhe) is refused, with OpenSSL and MbedTLS.

### New Directives and Options

- `Http2Cleartext on|off`, `WebSocketsOrigin`, `LimitRanges`, `LimitUploadParts`, `ServeSensitiveFiles on|off`, `IncludeOptional`, `SessionCookie secure=true`, and `FastConnect ... wait=<duration>` and `ProxyConnect ... wait=<duration>`.
- `authpass --rounds`, `watchdog --account`, `http --noverify`, and the premake options `--no-pie` and `--without`.
- JSON configuration reports unknown `http.*` keys, and adds `http.http2Cleartext`, `http.ssl.revoke`, `http.ssl.revokeChain`, `http.ssl.verify.depth`, `http.ssl.authority.path`, `http.websockets.origin` and `http.auth.session.secure`. A JSON include may be written `{ optional: 'pattern' }`.

### Platforms and Protocols

- **Platform support**: Linux, macOS and Windows (native and WSL) are built and tested. VxWorks is supported in source but is not built or tested by the manufacturer. FreeRTOS and ESP32 are not supported; a build for them stops with an unsupported-target error.
- **TLS support**: OpenSSL 3.0 or later (default and preferred) and MbedTLS 3.6.1 or later. LibreSSL is API-compatible through the OpenSSL backend.
- **HTTP protocols**: HTTP/1.0, HTTP/1.1, HTTP/2 over TLS, and HTTP/2 over cleartext when `Http2Cleartext` is on.
- **API**: Core HTTP and MPR APIs remain compatible with 9.2.0, with additions. `httpSetRoutePattern()`, `httpAddRouteParam()` and `httpAddRouteRequestHeaderCheck()` now return a status. `httpRedirectUri()` redirects to a target without template expansion, for targets derived from a request or a gateway. `HttpUploadFile.size` is an `MprOff`. `httpSetJail()` is removed.

## Known Issues

These are open in 9.3.0. In the commercial source distribution, the user information, section 10.2, gives the mitigation for each.

- On a Linux case-folding directory, and on platforms other than Linux, macOS and Windows, each existing non-ASCII path component costs a directory scan.
- A request whose body is larger than `LimitRequestForm` reserves its FastCGI application, proxy backend or CGI process slot before its body arrives.
- A secure listener with no certificate starts and fails every handshake, and in a JSON configuration `http.ssl.verify.depth` and `http.ssl.protocols` values are not fully validated.

## Corrections to the 9.2.0 Documentation

The 9.2.0 release notes and user information made these statements, which were not true of 9.2.0. Each is true of 9.3.0 because of the fix listed above, except where Known Issues says otherwise. The 9.2.0 documents are not reissued; a deployment that stays on 9.2.0 should read them with these corrections.

- *A pattern that needs a regular-expression engine fails at configuration parse in a build without PCRE2.* In 9.2.0 such a pattern was logged and dropped, and its route's authentication was lost.
- *Literal alternations are matched natively with the same meaning.* In 9.2.0 an unanchored consumer such as `Condition match` matched `^(alice|bob)$` against `malice`.
- *A route's authentication requirement is inherited by the paths it claims.* In 9.2.0 `Require secure`, a `Methods` restriction and a nested `AuthType none` each let requests fall through to an unprotected route.
- *Route case folding is probed from the document root.* In 9.2.0 this held for literal and prefix patterns but not for patterns matched by a regular-expression engine.
- *Privilege drop is fail-closed.* In 9.2.0 a failed account lookup under `http.server.account` in a JSON configuration was ignored.
- *A Digest credential is accepted once.* In 9.2.0 cache pruning could empty the nonce-count store.
- *CGI and FastCGI response framing is validated.* In 9.2.0 a header name with white space before the colon bypassed it.
- *Forked children no longer return into the server.* In 9.2.0 a failed proxy `launch=` program still did.
- *Windows reserved device names are refused.* In 9.2.0 a device name followed by a space passed.
- *The shipped mutual-TLS example authenticates clients.* In 9.2.0 issuer verification was off by default, so it accepted any self-signed certificate.
- *`Allow` and `Deny` restrict clients by address.* In 9.2.0 they restricted nobody.
- *The shipped `appweb.conf` is a production starting point with no handler beyond static file serving.* In 9.2.0 it did not start, and its CGI and FastCGI branches could serve script source.
- *The `Authorization` header is not passed to a proxied backend.* In 9.2.0 the proxy forwarded every request header.
- *OpenSSL 1.1.1 and MbedTLS 2.x are supported TLS backends.* Both are end of life with public vulnerabilities; 9.3.0 requires OpenSSL 3.0 or MbedTLS 3.6.1.
- The 9.2.0 release notes said the external HTTP/2 HPACK report was not fixed in that release. It is fixed in 9.3.0.

## Upgrading

Read Breaking Changes, then start the upgraded server against your configuration in a test environment. A configuration that stops startup names what to fix. Rebuild against OpenSSL 3.0 or MbedTLS 3.6.1 or later. Users must log in again after the upgrade.

## Resources

- **Homepage**: https://www.embedthis.com/appweb/
- **Documentation**: https://www.embedthis.com/appweb/doc/
- **GitHub**: https://github.com/embedthis/appweb
- **Support**: support@embedthis.com
- **Security Issues**: security@embedthis.com (private disclosure)

## License

Appweb is distributed under a dual license model:

- Commercial license for proprietary applications
- GPL v2+ for open source projects

See https://www.embedthis.com/licensing/ for details.

---

**Previous Release:** 9.2.0

**Full Changelog:** https://github.com/embedthis/appweb/compare/v9.2.0...v9.3.0
