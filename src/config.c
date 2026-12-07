/**
    config.c - Parse the configuration file.

    Copyright (c) All Rights Reserved. See details at the end of the file.
 */

/********************************* Includes ***********************************/

#include    "appweb.h"

/********************************** Locals *************************************/

static MprHash *directives;
static bool    chrooted;

/***************************** Forward Declarations ****************************/

static int addCondition(MaState *state, cchar *name, cchar *condition, int flags);
static int addUpdate(MaState *state, cchar *name, cchar *details, int flags);
static int conditionalDefinition(MaState *state, cchar *key);
static void closeBlock(MaState *state);
static int configError(MaState *state, cchar *key);
static MaState *createState(void);
static char *getDirective(char *line, char **valuep);
static void manageState(MaState *state, int flags);
static int parseFileInner(MaState *state, cchar *path);
static int parseInit(void);
static int setTarget(MaState *state, cchar *name, cchar *details);

#if ME_COM_SSL
static int checkSsl(MaState *state, bool modify);
#endif

/******************************************************************************/
/*
    Load modules builtin modules by default. Subsequent calls to the LoadModule directive will have no effect.
 */
PUBLIC int maLoadModules(void)
{
    int rc;

    rc = 0;
#if ME_COM_CGI
    rc += httpCgiInit(HTTP, mprCreateModule("cgi", NULL, NULL, HTTP));
#endif
#if ME_COM_ESP
    rc += httpEspInit(HTTP, mprCreateModule("esp", NULL, NULL, HTTP));
#endif
#if ME_COM_FAST && ME_UNIX_LIKE
    rc += httpFastInit(HTTP, mprCreateModule("fast", NULL, NULL, HTTP));
#endif
#if ME_COM_PROXY && ME_UNIX_LIKE
    rc += httpProxyInit(HTTP, mprCreateModule("proxy", NULL, NULL, HTTP));
#endif
#if ME_COM_TEST
    rc += httpTestInit(HTTP, mprCreateModule("test", NULL, NULL, HTTP));
#endif
#if ME_COM_TEST || ME_BENCHMARK
    rc += httpTestBenchInit(HTTP, mprCreateModule("testBench", NULL, NULL, HTTP));
#endif
#if ME_COM_TEST_WEBSOCKETS
    rc += httpTestWebSocketsInit(HTTP, mprCreateModule("testWebSockets", NULL, NULL, HTTP));
#endif
    return rc;
}


/*
    Configure handlers when an appweb.config is not being used
 */
PUBLIC int configureHandlers(HttpRoute *route)
{
    // Never serve script source; handlers added below for these extensions replace this mapping
    httpAddRouteHandler(route, "errorHandler", ME_HTTP_SCRIPT_EXTENSIONS);
#if ME_COM_CGI
    if (httpLookupStage("cgiHandler")) {
        char *path;
        /*
            Disabled by default so files are not served from the documents directory by default.
            httpAddRouteHandler(route, "cgiHandler", "cgi cgi-nph bat cmd pl py");
         */
        /*
            Add cgi-bin with a route for the /cgi-bin URL prefix.
         */
        path = "cgi-bin";
        if (mprPathExists(path, X_OK)) {
            HttpRoute *cgiRoute;
            cgiRoute = httpCreateAliasRoute(route, "/cgi-bin/", path, 0);
            httpSetRouteHandler(cgiRoute, "cgiHandler");
            httpFinalizeRoute(cgiRoute);
        }
    }
#endif
#if ME_COM_ESP
    if (httpLookupStage("espHandler")) {
        httpAddRouteHandler(route, "espHandler", "esp");
    }
#endif
#if ME_COM_EJS && DEPRECATED
    if (httpLookupStage("ejsHandler")) {
        httpAddRouteHandler(route, "ejsHandler", "ejs");
    }
#endif
#if ME_COM_PHP
    if (httpLookupStage("phpHandler")) {
        httpAddRouteHandler(route, "phpHandler", "php");
    }
#endif
    httpAddRouteHandler(route, "fileHandler", "");
    return 0;
}


PUBLIC int maConfigureServer(cchar *configFile, cchar *home, cchar *documents, cchar *ip, int port)
{
    HttpEndpoint *endpoint;
    HttpRoute    *route;

    route = httpGetDefaultRoute(0);
    if (maLoadModules() < 0) {
        return MPR_ERR_CANT_INITIALIZE;
    }
    if (configFile) {
        if (maParseConfig(configFile) < 0) {
            return MPR_ERR_CANT_INITIALIZE;
        }
    } else {
        if ((endpoint = httpCreateConfiguredEndpoint(0, home, documents, ip, port)) == 0) {
            return MPR_ERR_CANT_OPEN;
        }
        configureHandlers(route);
    }
    return 0;
}


static int openConfig(MaState *state, cchar *path)
{
    assert(state);
    assert(path && *path);

    state->filename = sclone(path);
    state->configDir = mprGetAbsPath(mprGetPathDir(state->filename));
    mprLog("info http", 3, "Parse %s", mprGetAbsPath(state->filename));
    if ((state->file = mprOpenFile(path, O_RDONLY | O_TEXT, 0444)) == 0) {
        mprLog("error http", 0, "Cannot open %s for config directives", path);
        return MPR_ERR_CANT_OPEN;
    }
    parseInit();
    return 0;
}


PUBLIC int maParseConfig(cchar *path)
{
    HttpRoute *route;
    MaState   *state;
    bool      json, yielding;
    int       rc;

    route = httpGetDefaultRoute(0);
    json = smatch(mprGetPathExt(path), "json");

    if (json) {
        rc = httpLoadConfig(route, path);
    } else {
        state = createState();
        yielding = mprSetThreadYield(NULL, 0);
        rc = maParseFile(state, path);
        mprSetThreadYield(NULL, yielding);
    }
    if (rc < 0) {
        return rc;
    }
    httpFinalizeRoute(route);
    // Finalization propagates configuration errors to ancestor routes
    if (route->error) {
        return MPR_ERR_BAD_STATE;
    }

    if (!json && (rc = httpCheckAuthorization(route)) < 0) {
        return rc;
    }
    if (mprHasMemError()) {
        mprLog("error appweb memory", 0, "Memory allocation error when initializing");
        return MPR_ERR_MEMORY;
    }
    return 0;
}


PUBLIC int maParseFile(MaState *state, cchar *path)
{
    MaState *topState;
    int     rc, lineNumber;

    assert(path && *path);
    if (!state) {
        lineNumber = 0;
        topState = state = createState();
    } else {
        topState = 0;
        lineNumber = state->lineNumber;
        state = maPushState(state);
    }
    rc = parseFileInner(state, path);
    if (!topState) {
        state = maPopState(state);
        state->lineNumber = lineNumber;
    }
    return rc;
}


static int parseFileInner(MaState *state, cchar *path)
{
    MaDirective *directive;
    MaState     *floor;
    char        *tok, *key, *line, *value;

    assert(state);
    assert(path && *path);

    // A closing directive may not pop below this file's initial state
    floor = state;

    if (openConfig(state, path) < 0) {
        return MPR_ERR_CANT_OPEN;
    }
    for (state->lineNumber = 1; state->file && (line = mprReadLine(state->file, 0, NULL)) != 0; state->lineNumber++) {
        for (tok = line; isspace((uchar) * tok); tok++);
        if (*tok == '\0' || *tok == '#') {
            continue;
        }
        state->key = 0;
        if ((key = getDirective(line, &value)) == 0) {
            continue;
        }
        if (!state->enabled) {
            /*
                Process conditional directives even in disabled blocks to keep the state stack balanced.
             */
            if (sncaselesscmp(key, "<if", 3) != 0 && sncaselesscmp(key, "</if", 4) != 0 &&
                sncaselesscmp(key, "<else", 5) != 0) {
                continue;
            }
        }
        if ((directive = mprLookupKey(directives, key)) == 0) {
            mprLog("error appweb config", 0, "Unknown directive \"%s\". At line %d in %s",
                   key, state->lineNumber, state->filename);
            return MPR_ERR_BAD_SYNTAX;
        }
        state->key = key;

        if ((*directive)(state, key, value) < 0) {
            mprLog("error appweb config", 0, "Error with directive \"%s\". At line %d in %s",
                   state->key, state->lineNumber, state->filename);
            return MPR_ERR_BAD_SYNTAX;
        }
        if (state->top->current == floor->prev) {
            mprLog("error appweb config", 0, "Too many closing blocks. At line %d in %s", state->lineNumber,
                   state->filename);
            return MPR_ERR_BAD_SYNTAX;
        }
        state = state->top->current;
    }
    /* EOF */
    if (state->prev && state->file == state->prev->file) {
        // An unclosed block is never finalized, so its route and authentication would be dropped
        mprLog("error appweb config", 0, "Unclosed directives in %s", state->filename);
        while (state->prev && state->file == state->prev->file) {
            state = state->prev;
        }
        mprCloseFile(state->file);
        return MPR_ERR_BAD_SYNTAX;
    }
    mprCloseFile(state->file);
    return 0;
}


/*
    Action mimeType program

    The program is tokenized with %T so ${HOME} expands. %P is not used: a bare program name must resolve from PATH.

    NOTE: the mime table is shared with the parent route, so Action is server-wide wherever it appears and the last
    one parsed for a MIME type wins.
 */
static int actionDirective(MaState *state, cchar *key, cchar *value)
{
    char *mimeType, *program;

    if (!maTokenize(state, value, "%S %T", &mimeType, &program)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    mprSetMimeProgram(state->route->mimeTypes, mimeType, program);
    return 0;
}


/*
    AddFilter filter [ext ext ext ...]
 */
static int addFilterDirective(MaState *state, cchar *key, cchar *value)
{
    char *filter, *extensions;

    if (!maTokenize(state, value, "%S ?*", &filter, &extensions)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpAddRouteFilter(state->route, filter, extensions, HTTP_STAGE_RX | HTTP_STAGE_TX) < 0) {
        mprLog("error appweb config", 0, "Cannot add filter %s", filter);
        return MPR_ERR_CANT_CREATE;
    }
    return 0;
}


/*
    AddInputFilter filter [ext ext ext ...]
 */
static int addInputFilterDirective(MaState *state, cchar *key, cchar *value)
{
    char *filter, *extensions;

    if (!maTokenize(state, value, "%S ?*", &filter, &extensions)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpAddRouteFilter(state->route, filter, extensions, HTTP_STAGE_RX) < 0) {
        mprLog("error appweb config", 0, "Cannot add filter %s", filter);
        return MPR_ERR_CANT_CREATE;
    }
    return 0;
}


/*
    AddLanguageSuffix lang ext [position]
    AddLanguageSuffix en .en before
 */
static int addLanguageSuffixDirective(MaState *state, cchar *key, cchar *value)
{
    char *lang, *ext, *position;
    int  flags;

    if (!maTokenize(state, value, "%S %S ?S", &lang, &ext, &position)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    flags = 0;
    if (scaselessmatch(position, "after")) {
        flags |= HTTP_LANG_AFTER;
    } else if (scaselessmatch(position, "before")) {
        flags |= HTTP_LANG_BEFORE;
    } else if (position) {
        return configError(state, key);
    }
    httpAddRouteLanguageSuffix(state->route, lang, ext, flags);
    return 0;
}


/*
    AddLanguageDir lang path
 */
static int addLanguageDirDirective(MaState *state, cchar *key, cchar *value)
{
    HttpRoute *route;
    char      *lang, *path;

    route = state->route;
    if (!maTokenize(state, value, "%S %S", &lang, &path)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if ((path = stemplate(path, route->vars)) == 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (mprIsPathRel(path)) {
        path = mprJoinPath(route->documents, path);
    }
    httpAddRouteLanguageDir(route, lang, mprGetAbsPath(path));
    return 0;
}


/*
    AddOutputFilter filter [ext ext ...]
 */
static int addOutputFilterDirective(MaState *state, cchar *key, cchar *value)
{
    char *filter, *extensions;

    if (!maTokenize(state, value, "%S ?*", &filter, &extensions)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpAddRouteFilter(state->route, filter, extensions, HTTP_STAGE_TX) < 0) {
        mprLog("error appweb config", 0, "Cannot add filter %s", filter);
        return MPR_ERR_CANT_CREATE;
    }
    return 0;
}


/*
    AddHandler handler [ext ext ...]
 */
static int addHandlerDirective(MaState *state, cchar *key, cchar *value)
{
    char *handler, *extensions;

    if (!maTokenize(state, value, "%S ?*", &handler, &extensions)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (!extensions) {
        extensions = "";
    } else if (smatch(extensions, "*")) {
        extensions = "";
    }
    if (httpAddRouteHandler(state->route, handler, extensions) < 0) {
        mprLog("error appweb config", 0, "Cannot add handler %s", handler);
        return MPR_ERR_CANT_CREATE;
    }
    return 0;
}


/*
    AddType mimeType ext
 */
static int addTypeDirective(MaState *state, cchar *key, cchar *value)
{
    char *ext, *mimeType;

    if (!maTokenize(state, value, "%S %S", &mimeType, &ext)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    mprAddMime(state->route->mimeTypes, ext, mimeType);
    return 0;
}


/*
    Alias /uriPrefix /path
 */
static int aliasDirective(MaState *state, cchar *key, cchar *value)
{
    HttpRoute *alias;
    MprPath   info;
    char      *prefix, *path;

    if (!maTokenize(state, value, "%S %P", &prefix, &path)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    mprGetPathInfo(path, &info);
    if (info.isDir) {
        /*
            Match the URI prefix and capture the remainder, which "run $1" maps to a filename.
            A prefix without a trailing "/" absorbs the separator so the capture does not carry
            a leading slash.
         */
        alias = httpCreateAliasRoute(state->route, prefix, path, 0);
    } else {
        alias = httpCreateAliasRoute(state->route, sjoin("^", prefix, NULL), 0, 0);
    }
    if (!alias) {
        mprLog("error appweb config", 0, "Cannot create Alias route for %s", prefix);
        return MPR_ERR_BAD_SYNTAX;
    }
    if (info.isDir) {
        httpSetRouteAliasPattern(alias, prefix);
        httpSetRouteTarget(alias, "run", "$1");
    } else {
        httpSetRouteTarget(alias, "run", path);
    }
    httpFinalizeRoute(alias);
    return 0;
}


/*
    Parse "from ADDRESS" for Allow and Deny. Return a numeric IP address or "all". Names, networks and prefixes are refused.
 */
static cchar *getClientAddress(MaState *state, cchar *key, cchar *value)
{
    struct in_addr  addr4;
    struct in6_addr addr6;
    char            *from, *spec, buf[INET6_ADDRSTRLEN];

    if (!maTokenize(state, value, "%S %S", &from, &spec) || !scaselessmatch(from, "from")) {
        return 0;
    }
    if (scaselessmatch(spec, "all")) {
        return "all";
    }
    if (inet_pton(AF_INET, spec, &addr4) == 1 && inet_ntop(AF_INET, &addr4, buf, sizeof(buf))) {
        return sclone(buf);
    }
    if (inet_pton(AF_INET6, spec, &addr6) == 1) {
        if (IN6_IS_ADDR_V4MAPPED(&addr6)) {
            memcpy(&addr4, &addr6.s6_addr[12], sizeof(addr4));
            if (inet_ntop(AF_INET, &addr4, buf, sizeof(buf))) {
                return sclone(buf);
            }
        } else if (inet_ntop(AF_INET6, &addr6, buf, sizeof(buf))) {
            return sclone(buf);
        }
    }
    mprLog("error appweb config", 0, "%s \"%s\" is not a numeric IP address or \"all\". Host names and networks "
           "are not supported. At line %d in %s", key, spec, state->lineNumber, state->filename);
    return 0;
}


/*
    Allow
 */
static int allowDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *client;

    if ((client = getClientAddress(state, key, value)) == 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpCheckRouteAccessOrder(state->route, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpSetAuthAllow(state->auth, client);
    return addCondition(state, "allowDeny", 0, 0);
}


/*
    AuthStore NAME
 */
static int authStoreDirective(MaState *state, cchar *key, cchar *value)
{
    if (httpSetAuthStore(state->auth, value) < 0) {
        mprLog("warn appweb config", 0, "The \"%s\" AuthStore is not available on this platform", value);
        return configError(state, key);
    }
    return 0;
}


/*
    AuthRealm name
 */
static int authRealmDirective(MaState *state, cchar *key, cchar *value)
{
    httpSetAuthRealm(state->auth, strim(value, "\"'", MPR_TRIM_BOTH));
    return 0;
}


/*
    AuthType basic|digest realm
    AuthType form realm login-page [login-service logout-service logged-in-page logged-out-page]
 */
static int authTypeDirective(MaState *state, cchar *key, cchar *value)
{
    char *type, *details, *loginPage, *loginService, *logoutService, *loggedInPage, *loggedOutPage, *realm;

    if (!maTokenize(state, value, "%S ?S ?*", &type, &realm, &details)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpCheckRouteAccessOrder(state->route, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    if (httpSetAuthType(state->auth, type, details) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
#if !ME_COM_ESP
    if (smatch(type, "app") && (state->auth->flags & HTTP_AUTH_REQUIRED)) {
        mprLog("error appweb config", 0, "AuthType app does not enforce the Require already configured for this "
               "route: that type leaves access control to the application and this server has no application "
               "handler. At line %d in %s", state->lineNumber, state->filename);
        return MPR_ERR_BAD_STATE;
    }
#endif
#if !ME_COM_SSL
    if (smatch(type, "basic") || smatch(type, "form")) {
        mprLog("warn appweb config", 0,
               "AuthType %s sends passwords in clear text and this build has no TLS. At line %d in %s",
               type, state->lineNumber, state->filename);
    }
#endif
    if (!smatch(type, "none")) {
        if (realm) {
            httpSetAuthRealm(state->auth, strim(realm, "\"'", MPR_TRIM_BOTH));
        } else if (!state->auth->realm) {
            /* Try to detect users forgetting to define a realm */
            mprLog("warn appweb config", 0, "Must define an AuthRealm before defining the AuthType");
        }
        if (details) {
            if (!maTokenize(state, details, "%S ?S ?S ?S ?S", &loginPage, &loginService, &logoutService,
                            &loggedInPage, &loggedOutPage)) {
                return MPR_ERR_BAD_SYNTAX;
            }
            if (loginPage && !*loginPage) {
                loginPage = 0;
            }
            if (loginService && !*loginService) {
                loginService = 0;
            }
            if (logoutService && !*logoutService) {
                logoutService = 0;
            }
            if (loggedInPage && !*loggedInPage) {
                loggedInPage = 0;
            }
            if (loggedOutPage && !*loggedOutPage) {
                loggedOutPage = 0;
            }
            httpSetAuthFormDetails(state->route, loginPage, loginService, logoutService, loggedInPage, loggedOutPage);
        }
        return addCondition(state, "auth", 0, 0);
    }
    return 0;
}


/*
    AuthAutoLogin username
 */
static int authAutoLoginDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *username;

    if (!maTokenize(state, value, "%S", &username)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetAuthUsername(state->auth, username);
    return 0;
}


/*
    AuthDigestQop none|auth
    Note: auth-int is unsupported
 */
static int authDigestQopDirective(MaState *state, cchar *key, cchar *value)
{
    if (!scaselessmatch(value, "none") && !scaselessmatch(value, "auth")) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetAuthQop(state->auth, value);
    return 0;
}


static int autoFinalize(MaState *state, cchar *key, cchar *value)
{
    httpSetRouteAutoFinalize(state->route, scaselessmatch(value, "true"));
    return 0;
}


/*
    Cache options
    Options:
        lifespan
        server=lifespan
        client=lifespan
        extensions="html,gif,..."
        methods="GET,PUT,*,..."
        types="mime-type,*,..."
        all | only | unique
 */
static int cacheDirective(MaState *state, cchar *key, cchar *value)
{
#if ME_HTTP_CACHE
    MprTicks lifespan, clientLifespan, serverLifespan;
    char     *option, *ovalue, *tok;
    char     *methods, *extensions, *types, *uris;
    int      flags;

    flags = 0;
    lifespan = clientLifespan = serverLifespan = 0;
    methods = uris = extensions = types = 0;

    for (option = stok(sclone(value), " \t", &tok); option; option = stok(0, " \t", &tok)) {
        if (*option == '/') {
            uris = option;
            if (tok) {
                /* Join the rest of the options back into one list of URIs */
                tok[-1] = ',';
            }
            break;
        }
        option = ssplit(option, " =\t,", &ovalue);
        ovalue = strim(ovalue, "\"'", MPR_TRIM_BOTH);
        if ((int) isdigit((uchar) * option)) {
            lifespan = httpGetTicks(option);

        } else if (smatch(option, "client")) {
            flags |= HTTP_CACHE_CLIENT;
            if (ovalue) {
                clientLifespan = httpGetTicks(ovalue);
            }

        } else if (smatch(option, "server")) {
            flags |= HTTP_CACHE_SERVER;
            if (ovalue) {
                serverLifespan = httpGetTicks(ovalue);
            }

        } else if (smatch(option, "extensions")) {
            extensions = ovalue;

        } else if (smatch(option, "types")) {
            types = ovalue;

        } else if (smatch(option, "unique")) {
            flags |= HTTP_CACHE_UNIQUE;

        } else if (smatch(option, "manual")) {
            flags |= HTTP_CACHE_MANUAL;

        } else if (smatch(option, "methods")) {
            methods = ovalue;

        } else {
            mprLog("error appweb config", 0, "Unknown Cache option '%s'", option);
            return MPR_ERR_BAD_SYNTAX;
        }
    }
    if (lifespan > 0 && !uris && !extensions && !types && !methods) {
        state->route->lifespan = lifespan;
    } else {
        httpAddCache(state->route, methods, uris, extensions, types, clientLifespan, serverLifespan, flags);
    }
    return 0;
#else
    mprLog("error appweb config", 0, "Cache directive not built in binary");
    return MPR_ERR_BAD_SYNTAX;
#endif
}


/*
    CanonicalName URI
 */
static int canonicalNameDirective(MaState *state, cchar *key, cchar *value)
{
    return httpSetRouteCanonicalName(state->route, value);
}


/*
    CgiEscape on|off
    Escape shell metacharacters in CGI and FastCGI environment variables
 */
static int cgiEscapeDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetRouteEnvEscape(state->route, on);
    return 0;
}


/*
    CgiPrefix prefix
    Prefix for the CGI and FastCGI environment variables made from request parameters
 */
static int cgiPrefixDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *prefix;

    if (!maTokenize(state, value, "%S", &prefix)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpSetRouteEnvPrefix(state->route, prefix) < 0) {
        mprLog("error appweb config", 0, "CgiPrefix \"%s\" is empty, begins with HTTP_ or HTTP-, or names a reserved variable",
            prefix);
        return MPR_ERR_BAD_ARGS;
    }
    return 0;
}


#if ME_UNIX_LIKE
// Resolve log paths before chroot, while relative paths still use the original working directory.
static int relocateLogPath(cchar **pathp, cchar *jail)
{
    cchar *path;
    char  *abs;

    path = *pathp;
    if (!path || *path == '\0' || smatch(path, "stdout") || smatch(path, "stderr") || smatch(path, "-")) {
        return 0;
    }
    abs = mprGetAbsPath(path);
    if (!mprIsPathContained(abs, jail)) {
        mprLog("error appweb", 0, "Log %s is outside the chroot %s and could not be rotated. "
               "Define the log inside the jail or use Chroot before the log", abs, jail);
        return MPR_ERR_BAD_STATE;
    }
    *pathp = mprJoinPath("/", mprGetRelPath(abs, jail));
    return 0;
}


static void addTrace(MprList *traces, HttpTrace *trace)
{
    if (trace && mprLookupItem(traces, trace) < 0) {
        mprAddItem(traces, trace);
    }
}


// Also visit routes under construction: they can share a trace object before belonging to a host.
static int relocateLogs(MaState *state, cchar *jail)
{
    HttpHost  *host;
    HttpRoute *route;
    HttpTrace *trace;
    MprList   *traces;
    MaState   *sp;
    int       nextHost, nextRoute, next;

    if (relocateLogPath(&MPR->logPath, jail) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    traces = mprCreateList(0, 0);
    addTrace(traces, HTTP->trace);
    for (ITERATE_ITEMS(HTTP->hosts, host, nextHost)) {
        if (host->defaultRoute) {
            addTrace(traces, host->defaultRoute->trace);
        }
        for (ITERATE_ITEMS(host->routes, route, nextRoute)) {
            addTrace(traces, route->trace);
        }
    }
    for (sp = state; sp; sp = sp->prev) {
        if (sp->route) {
            addTrace(traces, sp->route->trace);
        }
    }
    for (ITERATE_ITEMS(traces, trace, next)) {
        if (relocateLogPath(&trace->path, jail) < 0) {
            return MPR_ERR_BAD_STATE;
        }
    }
    return 0;
}


static int changeRoot(MaState *state, cchar *dir)
{
    if (relocateLogs(state, dir) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    if (chroot(dir) < 0) {
        if (errno == EPERM) {
            mprLog("error appweb", 0, "Must be super user to use chroot");
        } else {
            mprLog("error appweb", 0, "Cannot change root directory to %s, errno %d", dir, errno);
        }
        return MPR_ERR_CANT_ACCESS;
    }
    // Keep the working directory inside the jail
    if (chdir("/") < 0) {
        mprLog("error appweb", 0, "Cannot change directory to the root of %s, errno %d", dir, errno);
        return MPR_ERR_CANT_ACCESS;
    }
    chrooted = 1;
    mprLog("info appweb", 2, "Chroot to: \"%s\"", dir);
    return 0;
}
#endif /* ME_UNIX_LIKE */


PUBLIC int maChangeRoot(cchar *dir)
{
#if ME_UNIX_LIKE
    return changeRoot(NULL, dir);
#else
    mprLog("error appweb", 0, "Chroot is not supported on this operating system");
    return MPR_ERR_BAD_STATE;
#endif
}


PUBLIC bool maIsChrooted(void)
{
    return chrooted;
}


static int charSetDirective(MaState *state, cchar *key, cchar *value)
{
    httpSetRouteCharSet(state->route, value);
    return 0;
}

/*
    Chroot path
 */
static int chrootDirective(MaState *state, cchar *key, cchar *value)
{
#if ME_UNIX_LIKE
    MprKey *kp;
    cchar  *oldConfigDir;
    char   *home;

    home = httpMakePath(state->route, state->configDir, value);
    if (state->route->flags & HTTP_ROUTE_NO_LISTEN) {
        /* Not running a web server */
        if (chdir(home) < 0) {
            mprLog("error appweb config", 0, "Cannot change working directory to %s", home);
            return MPR_ERR_CANT_OPEN;
        }
        mprLog("info appweb config", 2, "Change directory to: \"%s\"", home);
    } else {
        // Relative log paths resolve from the current directory, so change root first
        if (changeRoot(state, home) < 0) {
            return MPR_ERR_BAD_SYNTAX;
        }
        /*
            Remap directories
         */
        oldConfigDir = state->configDir;
        state->configDir = mprGetAbsPath(mprGetRelPath(state->configDir, home));
        state->route->documents = mprGetAbsPath(mprGetRelPath(state->route->documents, home));
        state->route->home = state->route->documents;
        for (ITERATE_KEYS(state->route->vars, kp)) {
            if (sstarts(kp->data, oldConfigDir)) {
                kp->data = mprGetAbsPath(mprGetRelPath(kp->data, oldConfigDir));
            }
        }
    }
    return 0;
#else
    mprLog("error appweb config", 0, "Chroot directive not supported on this operating system\n");
    return MPR_ERR_BAD_SYNTAX;
#endif
}


/*
    </Route>, </Location>, </Directory>, </VirtualHost>, </If>
 */
static int closeDirective(MaState *state, cchar *key, cchar *value)
{
    if (maCheckBlockClose(state, key) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    closeBlock(state);
    return 0;
}


static void closeBlock(MaState *state)
{
    /*
        The order of route finalization will be from the inside. Route finalization causes the route to be added
        to the enclosing host. This ensures that nested routes are defined BEFORE outer/enclosing routes.
     */
    if (state->route != state->prev->route) {
        httpFinalizeRoute(state->route);
    }
    maPopState(state);
}


/*
    CoreDumps on|off

    Off by default: a core file holds TLS private keys, session ids and credentials
 */
static int coreDumpsDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    return mprSetCoreDumps(on) < 0 ? MPR_ERR_BAD_STATE : 0;
}


/*
    Condition [!] auth
    Condition [!] condition
    Condition [!] exists string
    Condition [!] directory string
    Condition [!] match string valuePattern
    Condition [!] secure
    Condition [!] unauthorized

    Strings can contain route->pattern and request ${tokens}
 */
static int conditionDirective(MaState *state, cchar *key, cchar *value)
{
    char *name, *details;
    int  not;

    if (!maTokenize(state, value, "%! ?S ?*", &not, &name, &details)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if ((scaselessmatch(name, "auth") || scaselessmatch(name, "allowDeny")) &&
        httpCheckRouteAccessOrder(state->route, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    return addCondition(state, name, details, not ? HTTP_ROUTE_NOT : 0);
}


/*
    CrossOrigin  origin=[client|all|*|NAME] [credentials=[yes|no]] [headers=HDR,...] [age=NN]
 */
static int crossOriginDirective(MaState *state, cchar *key, cchar *value)
{
    HttpRoute *route;
    char      *option, *ovalue, *tok;
    bool      sawOrigin;

    route = state->route;
    tok = sclone(value);
    sawOrigin = 0;
    while ((option = maGetNextArg(tok, &tok)) != 0) {
        option = ssplit(option, " =\t,", &ovalue);
        ovalue = strim(ovalue, "\"'", MPR_TRIM_BOTH);
        if (scaselessmatch(option, "origin")) {
            sawOrigin = 1;
            if (scaselessmatch(ovalue, "client")) {
                route->corsOrigin = MPR->emptyString;
            } else if (scaselessmatch(ovalue, "all")) {
                route->corsOrigin = sclone("*");
            } else {
                route->corsOrigin = sclone(ovalue);
            }

        } else if (scaselessmatch(option, "credentials")) {
            route->corsCredentials = httpGetBoolToken(ovalue);

        } else if (scaselessmatch(option, "headers")) {
            route->corsHeaders = sclone(ovalue);

        } else if (scaselessmatch(option, "age")) {
            route->corsAge = atoi(ovalue);

        } else {
            mprLog("error appweb config", 0, "Unknown CrossOrigin option %s", option);
            return MPR_ERR_BAD_SYNTAX;
        }
    }
    if (!sawOrigin) {
        mprLog("error appweb config", 0, "CrossOrigin: origin= argument is required");
        return MPR_ERR_BAD_SYNTAX;
    }
    if (route->corsCredentials && (!route->corsOrigin || !*route->corsOrigin || smatch(route->corsOrigin, "*"))) {
        mprLog("error appweb config", 0, "CrossOrigin: credentials requires an explicit non-wildcard origin");
        return MPR_ERR_BAD_STATE;
    }
    /*
        Need the options method for pre-flight requests
     */
    httpAddRouteMethods(route, "OPTIONS");
    route->flags |= HTTP_ROUTE_CORS;
    return 0;
}


#if ME_HTTP_DEFENSE
/*
    Defense name [Arg=Value]...

    Remedies: ban, cmd, delay, email, http, log
    Args: CMD, DELAY, FROM, IP, MESSAGE, PERIOD, STATUS, SUBJECT, TO, METHOD, URI
    Examples:
    Examples:
        Defense block REMEDY=ban PERIOD=30mins
        Defense report REMEDY=http URI=http://example.com/report
        Defense alarm REMEDY=cmd CMD="afplay klaxon.mp3"
        Defense slow REMEDY=delay PERIOD=10mins DELAY=1sec
        Defense fix REMEDY=cmd CMD="${MESSAGE} | sendmail admin@example.com"
        Defense notify REMEDY=email TO=info@example.com
        Defense firewall REMEDY=cmd CMD="iptables -A INPUT -s ${IP} -j DROP"
        Defense reboot REMEDY=restart
 */
static int defenseDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *name, *args;

    if (!maTokenize(state, value, "%S ?*", &name, &args)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpAddDefense(name, NULL, args) < 0) {
        mprLog("error appweb config", 0, "Defense \"%s\" names an unknown remedy", name);
        return MPR_ERR_BAD_STATE;
    }
    return 0;
}
#endif


static int defaultLanguageDirective(MaState *state, cchar *key, cchar *value)
{
    httpSetRouteDefaultLanguage(state->route, value);
    return 0;
}


/*
    Deny "from" address
 */
static int denyDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *client;

    if ((client = getClientAddress(state, key, value)) == 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpCheckRouteAccessOrder(state->route, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpSetAuthDeny(state->auth, client);
    return addCondition(state, "allowDeny", 0, 0);
}


/*
    <Directory path>
 */
static int directoryDirective(MaState *state, cchar *key, cchar *value)
{
    /*
        Directory must be deprecated because Auth directives inside a directory block applied to physical filenames.
        The router and Route directives cannot emulate this. The user needs to migrate such configurations to apply
        Auth directives to route URIs instead.
     */
    mprLog("warn config", 0,
           "The <Directory> directive is deprecated. Use <Route> with a Documents directive instead.");
    return MPR_ERR_BAD_SYNTAX;
}


/*
    DirectoryIndex paths...
 */
static int directoryIndexDirective(MaState *state, cchar *key, cchar *value)
{
    char *path, *tok;

    for (path = stok(sclone(value), " \t,", &tok); path; path = stok(0, " \t,", &tok)) {
        httpAddRouteIndex(state->route, path);
    }
    return 0;
}


/*
    Documents path
    DocumentRoot path
 */
static int documentsDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *path;

    if (!maTokenize(state, value, "%T", &path)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    path = mprJoinPath(state->configDir, httpExpandRouteVars(state->route, path));
    httpSetRouteDocuments(state->route, path);
    return 0;
}


/*
    <else>
 */
static int elseDirective(MaState *state, cchar *key, cchar *value)
{
    if (!state->conditional) {
        mprLog("error appweb config", 0, "<else> without <if>. At line %d in %s", state->lineNumber, state->filename);
        return MPR_ERR_BAD_SYNTAX;
    }
    // Enabled only if the if branch was not and the enclosing block is
    state->enabled = state->prev->enabled && !state->enabled;
    return 0;
}


/*
    ErrorDocument status URI
 */
static int errorDocumentDirective(MaState *state, cchar *key, cchar *value)
{
    char *uri;
    int  status;

    if (!maTokenize(state, value, "%N %S", &status, &uri)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpAddRouteErrorDocument(state->route, status, uri);
    return 0;
}


/*
    ErrorLog path
        [size=bytes]
        [level=0-5]
        [backup=count]
        [anew]
        [stamp=period]
 */
static int errorLogDirective(MaState *state, cchar *key, cchar *value)
{
    MprTicks stamp;
    cchar    *path;
    char     *option, *ovalue, *tok;
    ssize    size;
    int      level, flags, backup;

    if (mprGetCmdlineLogging()) {
        mprLog("info appweb config", 4, "Already logging. Ignoring ErrorLog directive");
        return 0;
    }
    size = MAXINT;
    stamp = 0;
    level = 0;
    backup = 0;
    path = 0;
    flags = 0;

    for (option = maGetNextArg(sclone(value), &tok); option; option = maGetNextArg(tok, &tok)) {
        if (!path) {
            if ((path = httpGetRouteVar(state->route, "LOG_DIR")) == 0) {
                path = ".";
            }
            path = mprJoinPath(path, httpExpandRouteVars(state->route, option));
        } else {
            option = ssplit(option, " =\t,", &ovalue);
            ovalue = strim(ovalue, "\"'", MPR_TRIM_BOTH);
            if (smatch(option, "size")) {
                if (httpGetSize(ovalue, &size) < 0) {
                    mprLog("error appweb config", 0, "%s size %s does not fit this platform", key, ovalue);
                    return MPR_ERR_BAD_SYNTAX;
                }

            } else if (smatch(option, "level")) {
                level = atoi(ovalue);

            } else if (smatch(option, "backup")) {
                backup = atoi(ovalue);

            } else if (smatch(option, "anew")) {
                flags |= MPR_LOG_ANEW;

            } else if (smatch(option, "stamp")) {
                stamp = httpGetTicks(ovalue);

            } else {
                mprLog("error appweb config", 0, "Unknown ErrorLog option %s", option);
            }
        }
    }
    if (size < (10 * 1000)) {
        mprLog("error appweb config", 0, "Size is too small. Must be larger than 10K");
        return MPR_ERR_BAD_SYNTAX;
    }
    if (path == 0) {
        mprLog("error appweb config", 0, "Missing filename");
        return MPR_ERR_BAD_SYNTAX;
    }
    mprSetLogBackup(size, backup, flags);

    if (!smatch(path, "stdout") && !smatch(path, "stderr")) {
        path = httpMakePath(state->route, state->configDir, path);
    }
    if (mprStartLogging(path, MPR_LOG_DETAILED) < 0) {
        mprLog("error appweb config", 0, "Cannot write to ErrorLog: %s", path);
        return MPR_ERR_BAD_SYNTAX;
    }
    mprSetLogLevel(level);
    mprLogConfig();
    if (stamp) {
        httpSetTimestamp(stamp);
    }
    return 0;
}


/*
    ExitTimeout msec
 */
static int exitTimeoutDirective(MaState *state, cchar *key, cchar *value)
{
    mprSetExitTimeout(httpGetTicks(value));
    return 0;
}


static int fixDotNetDigestAuth(MaState *state, cchar *key, cchar *value)
{
    state->route->flags |= smatch(value, "on") ? HTTP_ROUTE_DOTNET_DIGEST_FIX : 0;
    return 0;
}


/*
    FollowSymlinks on|off
 */
static int followSymlinksDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetRouteFollowSymlinks(state->route, on);
    return 0;
}


/*
    ServeSensitiveFiles on|off

    Off by default: version control, backup and editor files are answered as missing
 */
static int serveSensitiveFilesDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetRouteServeSensitive(state->route, on);
    return 0;
}


/*
    GroupAccount groupName
 */
static int groupAccountDirective(MaState *state, cchar *key, cchar *value)
{
    if (smatch(value, "_unchanged_")) {
        return 0;
    }
    if (mprGetDebugMode()) {
        mprLog("warn appweb config", 0, "GroupAccount %s ignored: --debugger suppresses the privilege drop. "
               "The server will continue to run as the invoking user.", value);
        return 0;
    }
    return httpSetGroupAccount(value);
}


/*
    Header [add|append|remove|set] name value
 */
static int headerDirective(MaState *state, cchar *key, cchar *value)
{
    char *cmd, *header, *hvalue;
    int  op;

    if (!maTokenize(state, value, "%S %S ?*", &cmd, &header, &hvalue)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (scaselessmatch(cmd, "add")) {
        op = HTTP_ROUTE_ADD_HEADER;
    } else if (scaselessmatch(cmd, "append")) {
        op = HTTP_ROUTE_APPEND_HEADER;
    } else if (scaselessmatch(cmd, "remove")) {
        op = HTTP_ROUTE_REMOVE_HEADER;
    } else if (scaselessmatch(cmd, "set")) {
        op = HTTP_ROUTE_SET_HEADER;
    } else {
        mprLog("error appweb config", 0, "Unknown Header directive operation: %s", cmd);
        return MPR_ERR_BAD_SYNTAX;
    }
    httpAddRouteResponseHeader(state->route, op, header, hvalue);
    return 0;
}


/*
    Home path
 */
static int homeDirective(MaState *state, cchar *key, cchar *value)
{
    char *path;

    if (!maTokenize(state, value, "%T", &path)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetRouteHome(state->route, path);
    return 0;
}


static int http2Directive(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpEnableHttp2(on);
    return 0;
}


/*
    Http2Cleartext [on|off]
    Accept prior-knowledge HTTP/2 (h2c) on plaintext listeners. Off by default: HTTP/2 is then offered only over TLS.
 */
static int http2CleartextDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpEnableHttp2Cleartext(on);
    return 0;
}


/*
    IgnoreEncodingErrors [on|off]
 */
static int ignoreEncodingErrorsDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetRouteIgnoreEncodingErrors(state->route, on);
    return 0;
}


/*
    Include pattern
    IncludeOptional pattern

    A pattern that matches no file is an error because the missing files usually carry authentication and access
    rules. IncludeOptional accepts a pattern that matches nothing and a file that does not exist.
 */
static int includeDirective(MaState *state, cchar *key, cchar *value)
{
    MprList *includes;
    char    *path, *pattern, *include;
    bool    optional;
    int     next;

    optional = scaselessmatch(key, "IncludeOptional");

    /*
        Must use %S and not %P because the path is relative to the appweb.conf file and not to the route home
     */
    if (!maTokenize(state, value, "%S", &value)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    value = mprGetAbsPath(mprJoinPath(state->configDir, httpExpandRouteVars(state->route, value)));

    if (strpbrk(value, "^$*+?([|{") == 0) {
        if (optional && !mprPathExists(value, R_OK)) {
            return 0;
        }
        if (maParseFile(state, value) < 0) {
            return MPR_ERR_CANT_OPEN;
        }
    } else {
        path = mprGetPathDir(mprJoinPath(state->route->home, value));
        path = stemplate(path, state->route->vars);
        pattern = mprGetPathBase(value);
        includes = mprGlobPathFiles(path, pattern, 0);
        if (mprGetListLength(includes) == 0 && !optional) {
            mprLog("error appweb config", 0, "Include pattern \"%s\" matches no file. Use IncludeOptional if this is "
                   "intended. At line %d in %s", value, state->lineNumber, state->filename);
            return MPR_ERR_CANT_FIND;
        }
        for (ITERATE_ITEMS(includes, include, next)) {
            if (maParseFile(state, include) < 0) {
                return MPR_ERR_CANT_OPEN;
            }
        }
    }
    return 0;
}


#if ME_HTTP_DIR
/*
    IndexOrder ascending|descending name|date|size
 */
static int indexOrderDirective(MaState *state, cchar *key, cchar *value)
{
    HttpDir *dir;
    char    *option;

    dir = httpGetDirObj(state->route);
    if (!maTokenize(state, value, "%S %S", &option, &dir->sortField)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    dir->sortField = 0;
    if (scaselessmatch(option, "ascending")) {
        dir->sortOrder = 1;
    } else if (scaselessmatch(option, "descending")) {
        dir->sortOrder = -1;
    } else {
        return configError(state, key);
    }
    if (dir->sortField) {
        dir->sortField = sclone(dir->sortField);
    }
    return 0;
}


/*
    IndexOptions FancyIndexing|FoldersFirst ... (set of options)
 */
static int indexOptionsDirective(MaState *state, cchar *key, cchar *value)
{
    HttpDir *dir;
    char    *option, *tok;

    dir = httpGetDirObj(state->route);
    option = stok(sclone(value), " \t", &tok);
    while (option) {
        if (scaselessmatch(option, "FancyIndexing")) {
            dir->fancyIndexing = 1;
        } else if (scaselessmatch(option, "HTMLTable")) {
            dir->fancyIndexing = 2;
        } else if (scaselessmatch(option, "FoldersFirst")) {
            dir->foldersFirst = 1;
        }
        option = stok(tok, " \t", &tok);
    }
    return 0;
}
#endif


/*
    <If DEFINITION>
 */
static int ifDirective(MaState *state, cchar *key, cchar *value)
{
    int cond;

    state = maPushState(state);
    state->block = sclone(key + 1);
    state->conditional = 1;
    if (state->enabled) {
        if ((cond = conditionalDefinition(state, value)) < 0) {
            return MPR_ERR_BAD_SYNTAX;
        }
        state->enabled = cond;
    }
    return 0;
}


/*
    InactivityTimeout msecs
 */
static int inactivityTimeoutDirective(MaState *state, cchar *key, cchar *value)
{
    if (!mprGetDebugMode()) {
        httpGraduateLimits(state->route, 0);
        state->route->limits->inactivityTimeout = httpGetTicks(value);
    }
    return 0;
}


// Limits read before routing come from the first host's default route on the endpoint. Elsewhere they are refused.
static int connectionLimit(MaState *state, cchar *key)
{
    HttpHost *host;

    host = state->host;
    if (state->route != host->defaultRoute || (host->parent && !host->defaultEndpoint)) {
        mprLog("error appweb config", 0, "%s applies to connections and cannot be set inside a Route or a "
               "VirtualHost without its own Listen. At line %d in %s", key, state->lineNumber, state->filename);
        return MPR_ERR_BAD_STATE;
    }
    return 0;
}


/*
    LimitPacket bytes
 */
static int limitPacketDirective(MaState *state, cchar *key, cchar *value)
{
    int size;

    httpGraduateLimits(state->route, 0);
    size = httpGetInt(value);
    if (size > (1024 * 1024)) {
        size = (1024 * 1024);
    }
    state->route->limits->packetSize = size;
    return 0;
}


/*
    LimitCache bytes
 */
static int limitCacheDirective(MaState *state, cchar *key, cchar *value)
{
    ssize size;

    if (httpGetSize(value, &size) < 0) {
        mprLog("error appweb config", 0, "%s %s does not fit this platform", key, value);
        return MPR_ERR_BAD_SYNTAX;
    }
    mprSetCacheLimits(state->host->responseCache, 0, 0, size, 0);
    return 0;
}


/*
    LimitCacheItem bytes
 */
static int limitCacheItemDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->cacheItemSize = httpGetInt(value);
    return 0;
}


/*
    LimitChunk bytes
 */
static int limitChunkDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->chunkSize = httpGetInt(value);
    return 0;
}


/*
    LimitClients count
 */
static int limitClientsDirective(MaState *state, cchar *key, cchar *value)
{
    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    if (httpCheckDefense(key) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpGraduateLimits(state->route, 0);
    state->route->limits->clientMax = httpGetInt(value);
    return 0;
}


/*
    LimitConnections count
 */
static int limitConnectionsDirective(MaState *state, cchar *key, cchar *value)
{
    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpGraduateLimits(state->route, 0);
    state->route->limits->connectionsMax = httpGetInt(value);
    return 0;
}


/*
    LimitConnectionsPerClient count
 */
static int limitConnectionsPerClientDirective(MaState *state, cchar *key, cchar *value)
{
    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpGraduateLimits(state->route, 0);
    state->route->limits->connectionsPerClientMax = httpGetInt(value);
    return 0;
}

/*
    LimitFiles count
 */
static int limitFilesDirective(MaState *state, cchar *key, cchar *value)
{
#if ME_UNIX_LIKE
    mprSetFilesLimit(httpGetInt(value));
#endif
    return 0;
}


/*
    LimitFrame bytes
 */
static int limitFrameDirective(MaState *state, cchar *key, cchar *value)
{
#if ME_HTTP_HTTP2
    int size;

    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpGraduateLimits(state->route, 0);
    size = httpGetInt(value);
    // RFC 9113 4.2: SETTINGS_MAX_FRAME_SIZE lies between 16K and 16M - 1
    if (size < HTTP2_MIN_FRAME_SIZE) {
        mprLog("error appweb config", 0, "LimitFrame must be at least %d", HTTP2_MIN_FRAME_SIZE);
        return MPR_ERR_BAD_ARGS;
    }
    if (size > HTTP2_MAX_FRAME_SIZE) {
        size = HTTP2_MAX_FRAME_SIZE;
    }
    state->route->limits->frameSize = size;
    return 0;
#else
    mprLog("error appweb config", 0, "HTTP/2 is not enabled");
    return MPR_ERR_CANT_ACCESS;
#endif
}


/*
    LimitKeepAlive count
 */
static int limitKeepAliveDirective(MaState *state, cchar *key, cchar *value)
{
    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpGraduateLimits(state->route, 0);
    state->route->limits->keepAliveMax = httpGetInt(value);
    return 0;
}


/*
    LimitMemory size

    Redline set to 85%
 */
static int limitMemoryDirective(MaState *state, cchar *key, cchar *value)
{
    ssize maxMem;

    if (httpGetSize(value, &maxMem) < 0) {
        mprLog("error appweb config", 0, "%s %s does not fit this platform", key, value);
        return MPR_ERR_BAD_SYNTAX;
    }
    mprSetMemLimits(maxMem / 100 * 85, maxMem, -1);
    return 0;
}


/*
    LimitProcesses count
 */
static int limitProcessesDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->processMax = httpGetInt(value);
    return 0;
}


/*
    LimitRequestsPerClient count
 */
static int limitRequestsPerClientDirective(MaState *state, cchar *key, cchar *value)
{
    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    if (httpCheckDefense(key) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpGraduateLimits(state->route, 0);
    state->route->limits->requestsPerClientMax = httpGetInt(value);
    return 0;
}


/*
    LimitRequestBody bytes
 */
static int limitRequestBodyDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->rxBodySize = httpGetNumber(value);
    return 0;
}


/*
    LimitRequestForm bytes
 */
static int limitRequestFormDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->rxFormSize = httpGetNumber(value);
    return 0;
}


/*
    LimitRequestFormCount count
 */
static int limitRequestFormCountDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->rxFormCount = httpGetInt(value);
    return 0;
}


/*
    LimitRequestHeaderLines count
 */
static int limitRequestHeaderLinesDirective(MaState *state, cchar *key, cchar *value)
{
    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpGraduateLimits(state->route, 0);
    state->route->limits->headerMax = httpGetInt(value);
    return 0;
}


/*
    LimitRequestHeader bytes
 */
static int limitRequestHeaderDirective(MaState *state, cchar *key, cchar *value)
{
    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpGraduateLimits(state->route, 0);
    state->route->limits->headerSize = httpGetInt(value);
    return 0;
}


/*
    LimitResponseBody bytes
 */
static int limitResponseBodyDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->txBodySize = httpGetNumber(value);
    return 0;
}


/*
    LimitSessions count
 */
static int limitSessionsDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->sessionMax = httpGetInt(value);
    return 0;
}


/*
    LimitStreams count
 */
static int limitStreamsDirective(MaState *state, cchar *key, cchar *value)
{
#if ME_HTTP_HTTP2
    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpGraduateLimits(state->route, 0);
    state->route->limits->streamsMax = httpGetInt(value);
    state->route->limits->txStreamsMax = httpGetInt(value);
    return 0;
#else
    mprLog("error appweb config", 0, "HTTP/2 is not enabled");
    return MPR_ERR_CANT_ACCESS;
#endif
}


/*
    LimitUri bytes
 */
static int limitUriDirective(MaState *state, cchar *key, cchar *value)
{
    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpGraduateLimits(state->route, 0);
    state->route->limits->uriSize = httpGetInt(value);
    return 0;
}


/*
    LimitUpload bytes
 */
static int limitUploadDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->uploadSize = httpGetNumber(value);
    return 0;
}


/*
    LimitRanges count
 */
static int limitRangesDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->rangesMax = httpGetInt(value);
    return 0;
}


/*
    LimitUploadParts count
 */
static int limitUploadPartsDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->uploadParts = httpGetInt(value);
    return 0;
}


/*
    LimitWindow bytes
 */
static int limitWindowDirective(MaState *state, cchar *key, cchar *value)
{
#if ME_HTTP_HTTP2
    int size;

    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpGraduateLimits(state->route, 0);
    size = httpGetInt(value);
    if (size > (1024 * 1024)) {
        size = (1024 * 1024);
    }
    state->route->limits->window = size;
    return 0;
#else
    mprLog("error appweb config", 0, "HTTP/2 is not enabled");
    return MPR_ERR_CANT_ACCESS;
#endif
}


/*
    LimitWorkers count
 */
static int limitWorkersDirective(MaState *state, cchar *key, cchar *value)
{
    int count;

    count = atoi(value);
    if (count < 1) {
        count = MAXINT;
    }
    mprSetMaxWorkers(count);
    return 0;
}


/*
    Listen ip:port          Listens only on the specified interface
    Listen ip               Listens only on the specified interface with the default port
    Listen port             Listens on both IPv4 and IPv6
    Listen port [multiple]  Allow multiple binding on the same port

    Where ip may be "::::::" for ipv6 addresses or may be enclosed in "[::]" if appending a port.
    Can provide http:// and https:// prefixes.
 */
static int listenDirective(MaState *state, cchar *key, cchar *value)
{
    HttpEndpoint *endpoint, *dual;
    HttpHost     *host;
    cchar        *ip, *address, *multiple;
    int          port;

    multiple = address = 0;
    if (!maTokenize(state, value, "%S ?S", &address, &multiple)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (multiple && !smatch(multiple, "multiple")) {
        return configError(state, key);
    }
    if (mprParseSocketAddress(address, &ip, &port, NULL, 80) < 0) {
        mprLog("error appweb config", 0, "Bad Listen directive: %s", address);
        return -1;
    }
    if (port == 0) {
        mprLog("error appweb config", 0, "Bad or missing port %d in Listen directive", port);
        return -1;
    }
    host = state->host;
    endpoint = httpCreateEndpoint(ip, port, NULL);
    if (smatch(multiple, "multiple")) {
        endpoint->multiple = 1;
    }
    if (!host->defaultEndpoint) {
        httpSetHostDefaultEndpoint(host, endpoint);
    }
    httpAddHostToEndpoint(endpoint, host);

    /*
        Single stack networks cannot support IPv4 and IPv6 with one socket. So create a specific IPv6 endpoint.
        This is currently used by VxWorks and Windows versions prior to Vista (i.e. XP)
     */
    if (!schr(address, ':') && mprHasIPv6() && !mprHasDualNetworkStack()) {
        dual = httpCreateEndpoint("::", port, NULL);
        httpAddHostToEndpoint(dual, host);
    }
    return 0;
}


/*
    ListenSecure ip:port
    ListenSecure ip
    ListenSecure port
    ListenSecure port [multiple]

    Where ip may be "::::::" for ipv6 addresses or may be enclosed in "[]" if appending a port.
 */
static int listenSecureDirective(MaState *state, cchar *key, cchar *value)
{
#if ME_COM_SSL
    HttpEndpoint *endpoint, *dual;
    HttpHost     *host;
    cchar        *address, *ip, *multiple;
    int          port;

    address = multiple = 0;
    if (!maTokenize(state, value, "%S ?S", &address, &multiple)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (multiple && !smatch(multiple, "multiple")) {
        return configError(state, key);
    }
    if (mprParseSocketAddress(address, &ip, &port, NULL, 443) < 0) {
        mprLog("error appweb config", 0, "Bad ListenSecure directive: %s", address);
        return -1;
    }
    if (port == 0) {
        mprLog("error appweb config", 0, "Bad or missing port %d in ListenSecure directive", port);
        return -1;
    }
    endpoint = httpCreateEndpoint(ip, port, NULL);
    if (smatch(multiple, "multiple")) {
        endpoint->multiple = 1;
    }
    if (checkSsl(state, 0) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }

    host = state->host;
    httpAddHostToEndpoint(endpoint, host);
    if (!host->secureEndpoint) {
        httpSetHostSecureEndpoint(host, endpoint);
    }
    httpSecureEndpoint(endpoint, state->route->ssl);

    /*
        Single stack networks cannot support IPv4 and IPv6 with one socket. So create a specific IPv6 endpoint.
        This is currently used by VxWorks and Windows versions prior to Vista (i.e. XP)
     */
    if (!schr(address, ':') && mprHasIPv6() && !mprHasDualNetworkStack()) {
        dual = httpCreateEndpoint("::", port, NULL);
        httpAddHostToEndpoint(dual, host);
        httpSecureEndpoint(dual, state->route->ssl);
    }
    return 0;
#else
    mprLog("error appweb config", 0, "Configuration lacks SSL support");
    return -1;
#endif
}


/*
    LogRoutes [full]
    Support two formats line for one line, and multiline with more fields
 */
static int logRoutesDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *full;

    if (!maTokenize(state, value, "?S", &full)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (!(state->flags & MA_PARSE_NON_SERVER)) {
        mprLog(0, 1, "HTTP Routes for '%s'", state->host->name ? state->host->name : "default");
        httpLogRoutes(state->host, smatch(full, "full"));
    }
    return 0;
}


/*
    LoadModulePath searchPath
 */
static int loadModulePathDirective(MaState *state, cchar *key, cchar *value)
{
    char *path;

    if (!maTokenize(state, value, "%T", &value)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    /*
         Search path is: USER_SEARCH : exeDir : /usr/lib/appweb/bin
     */
    path = stemplate(value, state->route->vars);
#ifdef ME_VAPP_PREFIX
    {
        char *sep = MPR_SEARCH_SEP;
        path = sjoin(path, sep, mprGetAppDir(), sep, ME_VAPP_PREFIX "/bin", NULL);
    }
#endif
    mprSetModuleSearchPath(path);
    return 0;
}


/*
    LoadModule name path
 */
static int loadModuleDirective(MaState *state, cchar *key, cchar *value)
{
    char *name, *path;

    if (!maTokenize(state, value, "%S %S", &name, &path)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (maLoadModule(name, path) < 0) {
        /*  Error messages already done */
        return MPR_ERR_CANT_CREATE;
    }
    return 0;
}


static int userToID(cchar *user)
{
#if ME_UNIX_LIKE
    struct passwd *pp;
    if ((pp = getpwnam(user)) == 0) {
        mprLog("error appweb config", 0, "Bad user: %s", user);
        return 0;
    }
    return pp->pw_uid;
#else
    return 0;
#endif
}


static int groupToID(cchar *group)
{
#if ME_UNIX_LIKE
    struct group *gp;
    if ((gp = getgrnam(group)) == 0) {
        mprLog("error appweb config", 0, "Bad group: %s", group);
        return MPR_ERR_CANT_ACCESS;
    }
    return gp->gr_gid;
#else
    return 0;
#endif
}


/*
    MakeDir owner:group:perms dir, ...
 */
static int makeDirDirective(MaState *state, cchar *key, cchar *value)
{
    MprPath info;
    char    *auth, *dirs, *path, *perms, *tok;
    cchar   *dir, *group, *owner;
    int     gid, mode, uid;

    if (!maTokenize(state, value, "%S ?*", &auth, &dirs)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    uid = gid = 0;
    mode = 0750;
    if (schr(auth, ':')) {
        owner = ssplit(auth, ":", &tok);
        if (owner && *owner) {
            if (snumber(owner)) {
                uid = (int) stoi(owner);
            } else if (smatch(owner, "APPWEB")) {
                uid = HTTP->uid;
            } else {
                uid = userToID(owner);
            }
        }
        group = ssplit(tok, ":", &perms);
        if (group && *group) {
            if (snumber(group)) {
                gid = (int) stoi(group);
            } else if (smatch(group, "APPWEB")) {
                gid = HTTP->gid;
            } else {
                gid = groupToID(group);
            }
        }
        if (perms && snumber(perms)) {
            mode = (int) stoiradix(perms, -1, NULL);
        } else {
            mode = 0;
        }
        if (gid < 0 || uid < 0) {
            return MPR_ERR_BAD_SYNTAX;
        }
    } else {
        dirs = auth;
        auth = 0;
    }
    tok = dirs;
    for (tok = sclone(dirs); (dir = stok(tok, ",", &tok)) != 0; ) {
        path = httpMakePath(state->route, state->configDir, dir);
        if (mprGetPathInfo(path, &info) == 0 && info.isDir) {
            continue;
        }
        if (mprMakeDir(path, mode, uid, gid, 1) < 0) {
            return MPR_ERR_BAD_SYNTAX;
        }
    }
    return 0;
}


/*
    Map "ext,ext,..." "newext, newext, newext"
    Map compressed
    Example: Map "css,html,js,less,xml" min.${1}.gz, min.${1}, ${1}.gz
 */
static int mapDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *extensions, *mappings;

    if (!maTokenize(state, value, "%S ?*", &extensions, &mappings)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (smatch(extensions, "compressed")) {
        httpAddRouteMapping(state->route, "css,html,js,less,txt,xml", "${1}.gz, min.${1}.gz, min.${1}");
    } else {
        httpAddRouteMapping(state->route, extensions, mappings);
    }
    return 0;
}


/*
    MemoryPolicy continue|restart
 */
static int memoryPolicyDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *policy;
    int   flags;

    flags = MPR_ALLOC_POLICY_EXIT;

    if (!maTokenize(state, value, "%S", &policy)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (scmp(policy, "restart") == 0) {
        // Exit so the supervisor can restart the server
        flags = MPR_ALLOC_POLICY_EXIT;

    } else if (scmp(policy, "continue") == 0) {
        flags = MPR_ALLOC_POLICY_PRUNE;

    } else if (scmp(policy, "abort") == 0) {
        flags = MPR_ALLOC_POLICY_ABORT;

    } else {
        mprLog("error appweb config", 0, "Unknown memory depletion policy '%s'", policy);
        return MPR_ERR_BAD_SYNTAX;
    }
    mprSetMemPolicy(flags);
    return 0;
}


/*
    Methods [add|remove|set] method, ...
 */
static int methodsDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *cmd, *methods;

    if (!maTokenize(state, value, "%S %*", &cmd, &methods)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (smatch(cmd, "add")) {
        httpAddRouteMethods(state->route, methods);
    } else if (smatch(cmd, "remove")) {
        httpRemoveRouteMethods(state->route, methods);
    } else if (smatch(cmd, "set")) {
        httpSetRouteMethods(state->route, methods);
    } else {
        return configError(state, key);
    }
    return 0;
}


/*
    MinWorkers count
 */
static int minWorkersDirective(MaState *state, cchar *key, cchar *value)
{
    mprSetMinWorkers((int) stoi(value));
    return 0;
}


/*
    Monitor Expression Period Defenses ....
 */
static int monitorDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *counter, *expr, *limit, *period, *relation, *defenses;

    if (!maTokenize(state, value, "%S %S %*", &expr, &period, &defenses)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    expr = strim(expr, "\"", MPR_TRIM_BOTH);
    if (!maTokenize(state, expr, "%S %S %S", &counter, &relation, &limit)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpAddMonitor(counter, relation, httpGetNumber(limit), httpGetTicks(period), defenses) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


#if ME_HTTP_DIR
/*
    Options Indexes
 */
static int optionsDirective(MaState *state, cchar *key, cchar *value)
{
    HttpDir *dir;
    char    *option, *tok;

    dir = httpGetDirObj(state->route);
    option = stok(sclone(value), " \t", &tok);
    while (option) {
        if (scaselessmatch(option, "Indexes")) {
            dir->enabled = 1;
        }
        option = stok(tok, " \t", &tok);
    }
    return 0;
}
#endif


/*
    Order Allow,Deny
    Order Deny,Allow
 */
static int orderDirective(MaState *state, cchar *key, cchar *value)
{
    if (httpCheckRouteAccessOrder(state->route, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    if (scaselesscmp(value, "Allow,Deny") == 0) {
        httpSetAuthOrder(state->auth, HTTP_ALLOW_DENY);
    } else if (scaselesscmp(value, "Deny,Allow") == 0) {
        httpSetAuthOrder(state->auth, HTTP_DENY_ALLOW);
    } else {
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


/*
    Param [!] name valuePattern
 */
static int paramDirective(MaState *state, cchar *key, cchar *value)
{
    char *field;
    int  not;

    if (!maTokenize(state, value, "?! %S %*", &not, &field, &value)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpAddRouteParam(state->route, field, value, not ? HTTP_ROUTE_NOT : 0) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


/*
    Prefix /URI-PREFIX
    NOTE: For nested routes, the prefix value will be appended out any existing parent route prefix.
    NOTE: Prefixes do append, but route patterns do not.
 */
static int prefixDirective(MaState *state, cchar *key, cchar *value)
{
    httpSetRoutePrefix(state->route, value);
    return 0;
}


/*
    Redirect [status|permanent|temp|seeother|gone] from to
    Redirect secure
 */
static int redirectDirective(MaState *state, cchar *key, cchar *value)
{
    HttpRoute *alias;
    char      *code, *uri, *path, *target;
    int       status;

    status = 0;
    code = 0;
    if (smatch(value, "secure")) {
#if !ME_COM_SSL
        mprLog("error appweb config", 0, "Redirect secure requires TLS, which is not included in this build");
        return MPR_ERR_BAD_STATE;
#endif
        uri = "/";
        path = "https://";

    } else if (value[0] == '/' || sncmp(value, "http://", 6) == 0) {
        if (!maTokenize(state, value, "%S %S", &uri, &path)) {
            return MPR_ERR_BAD_SYNTAX;
        }
        status = HTTP_CODE_MOVED_TEMPORARILY;
    } else {
        if (!maTokenize(state, value, "%S %S ?S", &code, &uri, &path)) {
            return MPR_ERR_BAD_SYNTAX;
        }
        if (scaselessmatch(code, "permanent")) {
            status = 301;
        } else if (scaselessmatch(code, "temp")) {
            status = 302;
        } else if (scaselessmatch(code, "seeother")) {
            status = 303;
        } else if (scaselessmatch(code, "gone")) {
            status = 410;
        } else if (scaselessmatch(code, "all")) {
            status = 0;
        } else if (snumber(code)) {
            status = atoi(code);
        } else {
            return configError(state, key);
        }
    }
    if (300 <= status && status <= 399 && (!path || *path == '\0')) {
        return configError(state, key);
    }
    if (status < 0 || uri == 0) {
        return configError(state, key);
    }

    if (smatch(value, "secure")) {
        /*
            Redirect "secure" does not need an alias route, just a route condition. Ignores code.
         */
        httpAddRouteCondition(state->route, "secure", path, HTTP_ROUTE_REDIRECT);

    } else {
        if ((alias = httpCreateAliasRoute(state->route, uri, 0, status)) == 0) {
            mprLog("error appweb config", 0, "Cannot create Redirect route for %s", uri);
            return MPR_ERR_BAD_SYNTAX;
        }
        target = (path) ? sfmt("%d %s", status, path) : code;
        httpSetRouteTarget(alias, "redirect", target);
        httpFinalizeRoute(alias);
    }
    return 0;
}


/*
    RequestParseTimeout msecs
 */
static int requestParseTimeoutDirective(MaState *state, cchar *key, cchar *value)
{
    if (connectionLimit(state, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
    httpGraduateLimits(state->route, 0);
    state->route->limits->requestParseTimeout = httpGetTicks(value);
    return 0;
}


/*
    RequestTimeout msecs
 */
static int requestTimeoutDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->requestTimeout = httpGetTicks(value);
    return 0;
}


/*
    Require ability|role|user|valid-user
    Require secure [age=secs] [domains]
 */
static int requireDirective(MaState *state, cchar *key, cchar *value)
{
    char *age, *type, *rest, *option, *ovalue, *tok;
    int  domains;

    if (!maTokenize(state, value, "%S ?*", &type, &rest)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpCheckRouteAccessOrder(state->route, key) < 0) {
        return MPR_ERR_BAD_STATE;
    }
#if !ME_COM_ESP
    if (state->auth->type && !(state->auth->type->flags & HTTP_AUTH_TYPE_CONDITION) &&
        scaselesscmp(type, "secure") != 0) {
        // AuthType app leaves authorization to the application, so Require cannot be enforced
        mprLog("error appweb config", 0, "Require %s is not enforced under AuthType %s: that type leaves access "
               "control to the application and this server has no application handler. At line %d in %s",
               type, state->auth->type->name, state->lineNumber, state->filename);
        return MPR_ERR_BAD_STATE;
    }
#endif
    if ((scaselesscmp(type, "ability") == 0 || scaselesscmp(type, "role") == 0 || scaselesscmp(type, "user") == 0) &&
        (!rest || *strim(rest, " \t,", MPR_TRIM_BOTH) == '\0')) {
        /* An empty role or ability requirement would admit every authenticated user */
        mprLog("error appweb config", 0, "Require %s names nothing. At line %d in %s", type, state->lineNumber,
               state->filename);
        return MPR_ERR_BAD_STATE;
    }
    if (scaselesscmp(type, "ability") == 0) {
        httpSetAuthRequiredAbilities(state->auth, rest);

        /* Support require group for legacy support */
    } else if (scaselesscmp(type, "role") == 0) {
        httpSetAuthRequiredAbilities(state->auth, rest);

    } else if (scaselesscmp(type, "secure") == 0) {
        domains = 0;
        age = 0;
        for (option = stok(sclone(rest), " \t", &tok); option; option = stok(0, " \t", &tok)) {
            option = ssplit(option, " =\t,", &ovalue);
            ovalue = strim(ovalue, "\"'", MPR_TRIM_BOTH);
            if (smatch(option, "age")) {
                age = sfmt("%lld", (int64) httpGetTicks(ovalue));
            } else if (smatch(option, "domains")) {
                domains = 1;
            }
        }
        if (age) {
            if (domains) {
                /* Negative age signifies subdomains */
                age = sjoin("-", age, NULL);
            }
        }
        addCondition(state, "secure", age, HTTP_ROUTE_STRICT_TLS | HTTP_ROUTE_REQUIRE_SECURE);

    } else if (scaselesscmp(type, "user") == 0) {
        httpSetAuthPermittedUsers(state->auth, rest);

    } else if (scaselesscmp(type, "valid-user") == 0) {
        httpSetAuthAnyValidUser(state->auth);

    } else {
        return configError(state, key);
    }
    return 0;
}


/*
    <Reroute pattern>
    Open an existing route
 */
static int rerouteDirective(MaState *state, cchar *key, cchar *value)
{
    HttpRoute *route;
    cchar     *pattern;
    int       not;

    state = maPushState(state);
    state->block = sclone(key + 1);
    if (state->enabled) {
        if (!maTokenize(state, value, "%!%S", &not, &pattern)) {
            return MPR_ERR_BAD_SYNTAX;
        }
        if (strstr(pattern, "${")) {
            pattern = sreplace(pattern, "${inherit}", state->route->pattern);
        }
        pattern = httpExpandRouteVars(state->route, pattern);
        if ((route = httpLookupRoute(state->host, pattern)) != 0) {
            state->route = route;
        } else {
            mprLog("error appweb config", 0, "Cannot open route %s", pattern);
            return MPR_ERR_CANT_OPEN;
        }
        /* Routes are added when the route block is closed (see closeDirective) */
        state->auth = state->route->auth;
    }
    return 0;
}


/*
    Reset routes
    Reset pipeline
 */
static int resetDirective(MaState *state, cchar *key, cchar *value)
{
    char *name;

    if (!maTokenize(state, value, "%S", &name)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (scaselessmatch(name, "routes")) {
        httpResetRoutes(state->host);

    } else if (scaselessmatch(name, "pipeline")) {
        httpResetRoutePipeline(state->route);

    } else {
        return configError(state, name);
    }
    return 0;
}


/*
    Role name abilities...
 */
static int roleDirective(MaState *state, cchar *key, cchar *value)
{
    char *name, *abilities;

    if (!maTokenize(state, value, "%S ?*", &name, &abilities)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpAddRole(state->auth, name, abilities) == 0) {
        mprLog("error appweb config", 0, "Cannot add role %s", name);
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


/*
    <Route pattern>
    NOTE: The route pattern should include the prefix when declared. When compiling the pattern, the prefix is removed.
 */
static int routeDirective(MaState *state, cchar *key, cchar *value)
{
    HttpRoute *parent;
    cchar     *pattern;
    int       not;

    state = maPushState(state);
    state->block = sclone(key + 1);
    if (state->enabled) {
        if (!maTokenize(state, value, "%!%S", &not, &pattern)) {
            return MPR_ERR_BAD_SYNTAX;
        }
        if (strstr(pattern, "${")) {
            pattern = sreplace(pattern, "${inherit}", state->route->pattern);
        }
        pattern = httpExpandRouteVars(state->route, pattern);
        parent = state->route;
        state->route = httpCreateInheritedRoute(parent);
        parent->children++;
        if (httpSetRoutePattern(state->route, pattern, not ? HTTP_ROUTE_NOT : 0) < 0) {
            return MPR_ERR_BAD_SYNTAX;
        }
        httpSetRouteHost(state->route, state->host);
        /* Routes are added when the route block is closed (see closeDirective) */
        state->auth = state->route->auth;
    }
    return 0;
}


/*
    RequestHeader [!] name valuePattern

    The given header must [not] be present for the route to match
 */
static int requestHeaderDirective(MaState *state, cchar *key, cchar *value)
{
    char *header;
    int  not;

    if (!maTokenize(state, value, "?! %S %*", &not, &header, &value)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpAddRouteRequestHeaderCheck(state->route, header, value, not ? HTTP_ROUTE_NOT : 0) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


static int scriptAliasDirective(MaState *state, cchar *key, cchar *value)
{
    HttpRoute *route;
    char      *handler, *prefix, *path;

    if (!maTokenize(state, value, "%S %S ?S", &prefix, &path, &handler)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (!handler) {
        handler = "cgiHandler";
    }
    if ((route = httpCreateAliasRoute(state->route, prefix, path, 0)) == 0) {
        mprLog("error appweb config", 0, "Cannot create ScriptAlias route for %s", prefix);
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpSetRouteHandler(route, handler) < 0) {
        return MPR_ERR_CANT_FIND;
    }
    httpSetRouteAliasPattern(route, prefix);
    httpSetRouteTarget(route, "run", "$1");
    httpFinalizeRoute(route);
    return 0;
}


/*
    ServerName URI
    ServerName *URI
    ServerName URI*
    ServerName /Regular Expression/
 */
static int serverNameDirective(MaState *state, cchar *key, cchar *value)
{
    return httpSetHostName(state->host, value);
}


// SessionCookie options take true or false. Any other spelling is refused.
static bool parseSessionCookieBoolean(cchar *option, cchar *value, bool *result)
{
    if (scaselessmatch(value, "true")) {
        *result = 1;
    } else if (scaselessmatch(value, "false")) {
        *result = 0;
    } else {
        mprLog("error appweb config", 0, "Bad SessionCookie %s value \"%s\". Use true or false", option, value);
        return 0;
    }
    return 1;
}


/*
    SessionCookie [name=NAME] [visible=true|false] [persist=true|false] [same=lax|strict|none]
 */
static int sessionCookieDirective(MaState *state, cchar *key, cchar *value)
{
    char *options, *option, *ovalue, *tok;
    bool flag;

    if (!maTokenize(state, value, "%*", &options)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (smatch(options, "disable") || smatch(options, "none")) {
        httpSetAuthSession(state->route->auth, 0);
        return 0;
    } else if (smatch(options, "enable")) {
        httpSetAuthSession(state->route->auth, 1);
        return 0;
    }
    for (option = maGetNextArg(options, &tok); option; option = maGetNextArg(tok, &tok)) {
        option = ssplit(option, " =\t,", &ovalue);
        ovalue = strim(ovalue, "\"'", MPR_TRIM_BOTH);
        if (!ovalue || *ovalue == '\0') continue;

        if (smatch(option, "visible")) {
            if (!parseSessionCookieBoolean(option, ovalue, &flag)) {
                return MPR_ERR_BAD_SYNTAX;
            }
            httpSetRouteSessionVisibility(state->route, flag);

        } else if (smatch(option, "name")) {
            httpSetRouteCookie(state->route, ovalue);

        } else if (smatch(option, "persist")) {
            if (!parseSessionCookieBoolean(option, ovalue, &flag)) {
                return MPR_ERR_BAD_SYNTAX;
            }
            httpSetRouteCookiePersist(state->route, flag);

        } else if (smatch(option, "secure")) {
            if (!parseSessionCookieBoolean(option, ovalue, &flag)) {
                return MPR_ERR_BAD_SYNTAX;
            }
            httpSetRouteCookieSecure(state->route, flag);

        } else if (smatch(option, "same")) {
            if (httpSetRouteCookieSame(state->route, ovalue) < 0) {
                mprLog("error appweb config", 0, "Bad SessionCookie same value \"%s\". Use lax, strict or none",
                       ovalue);
                return MPR_ERR_BAD_SYNTAX;
            }

        } else {
            mprLog("error appweb config", 0, "Unknown SessionCookie option %s", option);
            return MPR_ERR_BAD_SYNTAX;
        }
    }
    return 0;
}


/*
    SessionTimeout msecs
 */
static int sessionTimeoutDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->sessionTimeout = httpGetTicks(value);
    return 0;
}


/*
    XSRF on|off
 */
static int xsrfDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetRouteXsrf(state->route, on);
    return 0;
}


/*
    Set var value
 */
static int setDirective(MaState *state, cchar *key, cchar *value)
{
    char *var;

    if (!maTokenize(state, value, "%S %S", &var, &value)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetRouteVar(state->route, var, value);
    return 0;
}


/*
    SetConnector connector
 */
static int setConnectorDirective(MaState *state, cchar *key, cchar *value)
{
    if (httpSetRouteConnector(state->route, value) < 0) {
        mprLog("error appweb config", 0, "Cannot add handler %s", value);
        return MPR_ERR_CANT_CREATE;
    }
    return 0;
}


/*
    SetHandler handler
 */
static int setHandlerDirective(MaState *state, cchar *key, cchar *value)
{
    char *name;

    if (!maTokenize(state, value, "%S", &name)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpSetRouteHandler(state->route, name) < 0) {
        mprLog("error appweb config", 0, "Cannot add handler %s", name);
        return MPR_ERR_CANT_CREATE;
    }
    return 0;
}


/*
    ShowErrors on|off
 */
static int showErrorsDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetRouteShowErrors(state->route, on);
    return 0;
}


/*
    Source path
 */
static int sourceDirective(MaState *state, cchar *key, cchar *value)
{
    httpSetRouteSource(state->route, value);
    return 0;
}


#if ME_COM_SSL

static int checkSsl(MaState *state, bool modify)
{
    HttpRoute *route, *parent;
    MprList   *inherited;
    int       server;

    route = state->route;
    parent = route->parent;
    inherited = state->top->inheritedSsl;

    // Inside <ProxyConfig> the SSL object is the client side of the backend connection and takes client defaults
    server = (state->flags & MA_PARSE_PROXY_CLIENT) ? 0 : 1;

    if (server && route != state->host->defaultRoute) {
        /* The handshake applies only the host's TLS policy */
        mprLog("error appweb config", 0, "SSL directives configure a host and are not valid inside a Route. "
               "At line %d in %s", state->lineNumber, state->filename);
        return MPR_ERR_BAD_SYNTAX;
    }
    if (route->ssl == 0) {
        if (server && parent && parent->ssl) {
            route->ssl = mprCloneSsl(parent->ssl);
            mprAddItem(inherited, parent->ssl);
        } else {
            route->ssl = mprCreateSsl(server);
        }
    } else if (server && parent && route->ssl == parent->ssl) {
        route->ssl = mprCloneSsl(parent->ssl);
        mprAddItem(inherited, parent->ssl);

    } else if (server && modify && mprLookupItem(inherited, route->ssl) >= 0) {
        // Virtual hosts inherit TLS settings at creation, so later changes would apply only to the parent
        mprLog("error appweb config", 0, "SSL directive follows a VirtualHost that inherited this host's TLS "
               "configuration. Move it before the <VirtualHost> block. At line %d in %s",
               state->lineNumber, state->filename);
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


static int sslCaCertificatePathDirective(MaState *state, cchar *key, cchar *value)
{
#if !ME_COM_OPENSSL
    mprLog("error appweb config", 0, "SSLCACertificatePath %s is supported by the OpenSSL provider only. "
           "Use SSLCACertificateFile with a bundle", value);
    return MPR_ERR_BAD_STATE;
#else
    char *path;

    if (!maTokenize(state, value, "%P", &path)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    path = mprJoinPath(state->configDir, httpExpandRouteVars(state->route, path));
    if (!mprPathExists(path, R_OK)) {
        mprLog("error ssl", 0, "Cannot locate %s", path);
        return MPR_ERR_CANT_FIND;
    }
    mprSetSslCaPath(state->route->ssl, path);
    return 0;
#endif
}


static int sslCaCertificateFileDirective(MaState *state, cchar *key, cchar *value)
{
    char *path;

    if (!maTokenize(state, value, "%P", &path)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    path = mprJoinPath(state->configDir, httpExpandRouteVars(state->route, path));
    if (!mprPathExists(path, R_OK)) {
        mprLog("error ssl", 0, "Cannot locate %s", path);
        return MPR_ERR_CANT_FIND;
    }
    mprSetSslCaFile(state->route->ssl, path);
    return 0;
}


/*
    SSLCARevocationFile path
 */
static int sslCaRevocationFileDirective(MaState *state, cchar *key, cchar *value)
{
    char *path;

    if (!maTokenize(state, value, "%P", &path)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    path = mprJoinPath(state->configDir, httpExpandRouteVars(state->route, path));
    if (!mprPathExists(path, R_OK)) {
        mprLog("error ssl", 0, "Cannot locate %s", path);
        return MPR_ERR_CANT_FIND;
    }
    mprSetSslRevoke(state->route->ssl, path);
    return 0;
}


/*
    SSLCARevocationCheck [chain|leaf]

    Chain applies the revocation list to every certificate in the peer's chain and requires a revocation list
    for each authority in that chain. Leaf checks only the peer certificate, so a certificate issued under a
    revoked authority is still accepted.
 */
static int sslCaRevocationCheckDirective(MaState *state, cchar *key, cchar *value)
{
    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (smatch(value, "chain")) {
        mprSetSslRevokeChain(state->route->ssl, 1);
    } else if (smatch(value, "leaf")) {
        mprSetSslRevokeChain(state->route->ssl, 0);
    } else {
        mprLog("error ssl", 0, "Unknown SSLCARevocationCheck value \"%s\". Use chain or leaf.", value);
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


static int sslCertificateFileDirective(MaState *state, cchar *key, cchar *value)
{
    char *path;

    if (!maTokenize(state, value, "%P", &path)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    path = mprJoinPath(state->configDir, httpExpandRouteVars(state->route, path));
    if (!mprPathExists(path, R_OK)) {
        mprLog("error ssl", 0, "Cannot locate %s", path);
        return MPR_ERR_CANT_FIND;
    }
    mprSetSslCertFile(state->route->ssl, path);
    return 0;
}


static int sslCertificateKeyFileDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *path;

    if (sstarts(value, "pkcs11:")) {
        path = value;
    } else {
        if (!maTokenize(state, value, "%P", &path)) {
            return MPR_ERR_BAD_SYNTAX;
        }
        path = mprJoinPath(state->configDir, httpExpandRouteVars(state->route, path));
        if (!mprPathExists(path, R_OK)) {
            mprLog("error ssl", 0, "Cannot locate %s", path);
            return MPR_ERR_CANT_FIND;
        }
    }
    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    mprSetSslKeyFile(state->route->ssl, path);
    return 0;
}


static int sslCipherSuiteDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *cipher;

    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if ((cipher = mprGetSslInsecureCipher(value)) != 0) {
        mprLog("error appweb config", 0, "Insecure cipher \"%s\" is not permitted", cipher);
        return MPR_ERR_BAD_SYNTAX;
    }
    mprAddSslCiphers(state->route->ssl, value);
    return 0;
}


/*
    SSLVerifyClient [none|optional|require]
 */
static int sslVerifyClientDirective(MaState *state, cchar *key, cchar *value)
{
    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (smatch(value, "on")) {
        value = "require";
    } else if (smatch(value, "off")) {
        value = "none";
    }
    if (!smatch(value, "none") && !smatch(value, "optional") && !smatch(value, "require")) {
        mprLog("error appweb config", 0, "Unknown SSLVerifyClient value \"%s\". Use none, optional or require.", value);
        return MPR_ERR_BAD_SYNTAX;
    }
    mprVerifySslPeer(state->route->ssl, value);
    return 0;
}


/*
    SSLVerifyDepth N
 */
#define MA_MAX_SSL_DEPTH 100                /* Longest certificate chain a listener will verify */

static int sslVerifyDepthDirective(MaState *state, cchar *key, cchar *value)
{
    int64 depth;

    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (!snumber(value) || (depth = stoi(value)) < 0 || depth > MA_MAX_SSL_DEPTH) {
        mprLog("error appweb config", 0, "Bad SSLVerifyDepth value \"%s\". Use a number from 0 to %d.", value,
               MA_MAX_SSL_DEPTH);
        return MPR_ERR_BAD_SYNTAX;
    }
    mprVerifySslDepth(state->route->ssl, (int) depth);
    return 0;
}


/*
    SSLVerifyIssuer [on|off]
 */
static int sslVerifyIssuerDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    mprVerifySslIssuer(state->route->ssl, on);
    return 0;
}


/*
    SSLProtocol [+|-] protocol
 */
static int sslProtocolDirective(MaState *state, cchar *key, cchar *value)
{
    char *word, *tok;
    int  mask, protoMask;

    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    protoMask = 0;
    word = stok(sclone(value), " \t", &tok);
    while (word) {
        mask = -1;
        if (*word == '-') {
            word++;
            mask = 0;
        } else if (*word == '+') {
            word++;
        }
        if (scaselesscmp(word, "SSLv2") == 0) {
            protoMask &= ~(MPR_PROTO_SSLV2 & ~mask);
            protoMask |= (MPR_PROTO_SSLV2 & mask);

        } else if (scaselesscmp(word, "SSLv3") == 0) {
            protoMask &= ~(MPR_PROTO_SSLV3 & ~mask);
            protoMask |= (MPR_PROTO_SSLV3 & mask);

        } else if (scaselesscmp(word, "TLSv1") == 0) {
            /* Enable or disable all of TLS 1.X */
            protoMask &= ~(MPR_PROTO_TLSV1 & ~mask);
            protoMask |= (MPR_PROTO_TLSV1 & mask);

        } else if (scaselesscmp(word, "TLSv1.0") == 0) {
            protoMask &= ~(MPR_PROTO_TLSV1_0 & ~mask);
            protoMask |= (MPR_PROTO_TLSV1_0 & mask);

        } else if (scaselesscmp(word, "TLSv1.1") == 0) {
            protoMask &= ~(MPR_PROTO_TLSV1_1 & ~mask);
            protoMask |= (MPR_PROTO_TLSV1_1 & mask);

        } else if (scaselesscmp(word, "TLSv1.2") == 0) {
            protoMask &= ~(MPR_PROTO_TLSV1_2 & ~mask);
            protoMask |= (MPR_PROTO_TLSV1_2 & mask);

        } else if (scaselesscmp(word, "TLSv1.3") == 0) {
            protoMask &= ~(MPR_PROTO_TLSV1_3 & ~mask);
            protoMask |= (MPR_PROTO_TLSV1_3 & mask);

        } else if (scaselesscmp(word, "ALL") == 0) {
            protoMask &= ~(MPR_PROTO_ALL & ~mask);
            protoMask |= (MPR_PROTO_ALL & mask);

        } else {
            mprLog("error appweb config", 0, "Unknown SSLProtocol value \"%s\". At line %d in %s", word,
                   state->lineNumber, state->filename);
            return MPR_ERR_BAD_SYNTAX;
        }
        word = stok(0, " \t", &tok);
    }
    if (!(protoMask & (MPR_PROTO_TLSV1_2 | MPR_PROTO_TLSV1_3))) {
        /* Older protocols are refused by both providers */
        mprLog("error appweb config", 0, "SSLProtocol enables no supported protocol: TLSv1.2 or TLSv1.3 is required. "
               "At line %d in %s", state->lineNumber, state->filename);
        return MPR_ERR_BAD_SYNTAX;
    }
    mprSetSslProtocols(state->route->ssl, protoMask);
    return 0;
}


static int sslPreload(MaState *state, cchar *key, cchar *value)
{
    if (mprPreloadSsl(state->route->ssl, MPR_SOCKET_SERVER) < 0) {
        mprLog("error appweb config", 0, "Cannot preload SSL configuration");
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


static int sslEngine(MaState *state, cchar *key, cchar *value)
{
#if !ME_COM_OPENSSL
    mprLog("error appweb config", 0, "SSLEngine is supported by the OpenSSL provider only");
    return MPR_ERR_BAD_STATE;
#else
    if (checkSsl(state, 1) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    mprSetSslDevice(state->route->ssl, value);
    return 0;
#endif
}
#endif /* ME_COM_SSL */

/*
    Stealth on|off
 */
static int stealthDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetRouteStealth(state->route, on);
    return 0;
}


/*
    StreamInput [!] mimeType [uri]
 */
static int streamInputDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *mime, *uri;
    int   disable;

    if (!maTokenize(state, value, "%! ?S ?S", &disable, &mime, &uri)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetStreaming(state->host, mime, uri, !disable);
    return 0;
}


/*
    Target close [immediate]
    Target redirect status URI
    Target run ${DOCUMENT_ROOT}/${request:uri}
    Target run ${controller}-${name}
    Target write [-r] status "Hello World\r\n"
 */
static int targetDirective(MaState *state, cchar *key, cchar *value)
{
    char *name, *details;

    if (!maTokenize(state, value, "%S ?*", &name, &details)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    return setTarget(state, name, details);
}


/*
    Template routeName
 */
static int templateDirective(MaState *state, cchar *key, cchar *value)
{
    httpSetRouteTemplate(state->route, value);
    return 0;
}


/*
    ThreadStack bytes
 */
static int threadStackDirective(MaState *state, cchar *key, cchar *value)
{
    mprSetThreadStackSize(httpGetInt(value));
    return 0;
}

/*
    Trace options
    Options:
        first=NN
        errors=NN
        complete=NN
        connection=NN
        headers=NN
        context=NN
        close=NN
        rx=NN
        tx=NN
        content=MAX_SIZE
 */
static int traceDirective(MaState *state, cchar *key, cchar *value)
{
    state->route->trace = httpCreateTrace(state->route->trace);
    return maTraceDirective(state, state->route->trace, key, value);
}


PUBLIC int maTraceDirective(MaState *state, HttpTrace *trace, cchar *key, cchar *value)
{
    char  *option, *ovalue, *tok;
    ssize size;

    for (option = stok(sclone(value), " \t", &tok); option; option = stok(0, " \t", &tok)) {
        option = ssplit(option, " =\t,", &ovalue);
        ovalue = strim(ovalue, "\"'", MPR_TRIM_BOTH);
        if (smatch(option, "content")) {
            if (httpGetSize(ovalue, &size) < 0) {
                mprLog("error appweb config", 0, "%s content %s does not fit this platform", key, ovalue);
                return MPR_ERR_BAD_SYNTAX;
            }
            httpSetTraceContentSize(trace, size);
        } else {
            httpSetTraceEventLevel(trace, option, atoi(ovalue));
        }
    }
    return 0;
}


/*
    TraceLog path|-
        [size=bytes]
        [level=0-5]
        [backup=count]
        [anew]
        [format="format"]
        [type="common|detail"]
 */
static int traceLogDirective(MaState *state, cchar *key, cchar *value)
{
    state->route->trace = httpCreateTrace(state->route->trace);
    return maTraceLogDirective(state, state->route->trace, key, value);
}


PUBLIC int maTraceLogDirective(MaState *state, HttpTrace *trace, cchar *key, cchar *value)
{
    cchar *path;
    char  *format, *option, *ovalue, *tok, *formatter;
    ssize size;
    int   flags, backup, level;

    size = MAXINT;
    backup = 0;
    flags = 0;
    path = 0;
    format = ME_HTTP_LOG_FORMAT;
    formatter = "detail";
    level = 0;

    if (trace->flags & MPR_LOG_CMDLINE) {
        mprLog("info appweb config", 4, "Already tracing. Ignoring TraceLog directive");
        return 0;
    }
    for (option = maGetNextArg(sclone(value), &tok); option; option = maGetNextArg(tok, &tok)) {
        if (!path) {
            if ((path = httpGetRouteVar(state->route, "LOG_DIR")) == 0) {
                path = ".";
            }
            path = mprJoinPath(path, httpExpandRouteVars(state->route, option));
        } else {
            option = ssplit(option, " =\t,", &ovalue);
            ovalue = strim(ovalue, "\"'", MPR_TRIM_BOTH);
            if (smatch(option, "anew")) {
                flags |= MPR_LOG_ANEW;

            } else if (smatch(option, "backup")) {
                backup = atoi(ovalue);

            } else if (smatch(option, "format")) {
                format = ovalue;

            } else if (smatch(option, "level")) {
                level = (int) stoi(ovalue);

            } else if (smatch(option, "size")) {
                if (httpGetSize(ovalue, &size) < 0) {
                    mprLog("error appweb config", 0, "%s size %s does not fit this platform", key, ovalue);
                    return MPR_ERR_BAD_SYNTAX;
                }

            } else if (smatch(option, "formatter")) {
                formatter = ovalue;

            } else {
                mprLog("error appweb config", 0, "Unknown TraceLog option %s", option);
            }
        }
    }
    if (size < HTTP_TRACE_MIN_LOG_SIZE) {
        size = HTTP_TRACE_MIN_LOG_SIZE;
    }
    if (path == 0) {
        mprLog("error appweb config", 0, "Missing TraceLog filename");
        return MPR_ERR_BAD_SYNTAX;
    }
    if (formatter) {
        httpSetTraceFormatterName(trace, formatter);
    }
    if (!smatch(path, "stdout") && !smatch(path, "stderr")) {
        path = httpMakePath(state->route, state->configDir, path);
    }
    if (httpSetTraceLogFile(trace, path, size, backup, format, flags) < 0) {
        return MPR_ERR_CANT_OPEN;
    }
    httpSetTraceLevel(trace, level);
    return 0;
}


/*
    TypesConfig path
 */
static int typesConfigDirective(MaState *state, cchar *key, cchar *value)
{
    char *path;

    path = httpMakePath(state->route, state->configDir, value);
    if ((state->route->mimeTypes = mprCreateMimeTypes(path)) == 0) {
        mprLog("error appweb config", 0, "Cannot open TypesConfig mime file %s", path);
        state->route->mimeTypes = mprCreateMimeTypes(NULL);
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


/*
    UnloadModule name [timeout]
 */
static int unloadModuleDirective(MaState *state, cchar *key, cchar *value)
{
    MprModule *module;
    HttpStage *stage;
    char      *name, *timeout;

    timeout = MA_UNLOAD_TIMEOUT;
    if (!maTokenize(state, value, "%S ?S", &name, &timeout)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if ((module = mprLookupModule(name)) == 0) {
        mprLog("error appweb config", 0, "Cannot find module stage %s", name);
        return MPR_ERR_BAD_SYNTAX;
    }
    if ((stage = httpLookupStage(module->name)) != 0 && stage->match) {
        mprLog("error appweb config", 0, "Cannot unload module %s due to match routine", module->name);
        return MPR_ERR_BAD_SYNTAX;
    } else {
        module->timeout = httpGetTicks(timeout);
    }
    return 0;
}


/*
   Update param var value
   Update cmd commandLine
 */
static int updateDirective(MaState *state, cchar *key, cchar *value)
{
    char *name, *rest;

    if (!maTokenize(state, value, "%S %*", &name, &rest)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    return addUpdate(state, name, rest, 0);
}


/*
    User name password roles...
 */
static int userDirective(MaState *state, cchar *key, cchar *value)
{
    char *name, *password, *roles;

    if (!maTokenize(state, value, "%S %S ?*", &name, &password, &roles)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (httpAddUser(state->auth, name, password, roles) == 0) {
        mprLog("error appweb config", 0, "Cannot add user %s", name);
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


/*
    UserAccount username
 */
static int userAccountDirective(MaState *state, cchar *key, cchar *value)
{
    if (smatch(value, "_unchanged_")) {
        return 0;
    }
    if (mprGetDebugMode()) {
        mprLog("warn appweb config", 0, "UserAccount %s ignored: --debugger suppresses the privilege drop. "
               "The server will continue to run as the invoking user.", value);
        return 0;
    }
    return httpSetUserAccount(value);
}


/*
    <VirtualHost ip[:port] ...>
 */
static int virtualHostDirective(MaState *state, cchar *key, cchar *value)
{
    HttpRoute *parent;

    state = maPushState(state);
    state->block = sclone(key + 1);
    if (state->enabled) {
        /*
            Inherit the current default route configuration (only)
            Other routes are not inherited due to the reset routes below
         */
        parent = httpGetHostDefaultRoute(state->host);
        state->route = httpCreateInheritedRoute(parent);
        parent->children++;
        state->auth = state->route->auth;
        state->host = httpCloneHost(state->host);
        httpSetRouteHost(state->route, state->host);
        httpSetHostDefaultRoute(state->host, state->route);

        if (value) {
            httpSetHostName(state->host, ssplit(sclone(value), " \t,", NULL));
            /*
                Save the endpoints until the close of the VirtualHost so closeVirtualHostDirective can
                add the virtual host to the specified endpoints.
             */
            state->endpoints = sclone(value);
        } else {
            mprLog("error appweb config", 0, "Missing virtual host endpoints");
            return MPR_ERR_BAD_SYNTAX;
        }
    }
    return 0;
}


/*
    </VirtualHost>
 */
static int closeVirtualHostDirective(MaState *state, cchar *key, cchar *value)
{
    HttpEndpoint *endpoint;
    cchar        *address, *ip;
    char         *addresses, *tok;
    int          port;

    if (maCheckBlockClose(state, key) < 0) {
        return MPR_ERR_BAD_SYNTAX;
    }
    if (state->enabled) {
        if (state->endpoints && *state->endpoints) {
            for (addresses = sclone(state->endpoints); (address = stok(addresses, " \t,", &tok)) != 0 ;
                 addresses = tok) {
                if (mprParseSocketAddress(address, &ip, &port, NULL, -1) < 0) {
                    mprLog("error appweb config", 0, "Bad virtual host endpoint %s", address);
                    return MPR_ERR_BAD_SYNTAX;
                }
                if ((endpoint = httpLookupEndpoint(ip, port)) == 0) {
                    mprLog("error appweb config", 0, "Cannot find listen directive for virtual host %s", address);
                    return MPR_ERR_BAD_SYNTAX;
                } else {
                    httpAddHostToEndpoint(endpoint, state->host);
                }
            }
        }
    }
    closeBlock(state);
    return 0;
}


/*
    PreserveFrames [on|off]
 */
static int preserveFramesDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetRoutePreserveFrames(state->route, on);
    return 0;
}


#if ME_HTTP_WEB_SOCKETS
static int limitWebSocketsDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->webSocketsMax = httpGetInt(value);
    return 0;
}


static int limitWebSocketsMessageDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->webSocketsMessageSize = httpGetInt(value);
    return 0;
}


static int limitWebSocketsFrameDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->webSocketsFrameSize = httpGetInt(value);
    return 0;
}


static int limitWebSocketsPacketDirective(MaState *state, cchar *key, cchar *value)
{
    httpGraduateLimits(state->route, 0);
    state->route->limits->webSocketsPacketSize = httpGetInt(value);
    return 0;
}
#endif


#if ME_HTTP_UPLOAD
/*
    UploadDir path
 */
static int uploadDirDirective(MaState *state, cchar *key, cchar *value)
{
    cchar *path;

    path = httpMakePath(state->route, state->configDir, value);
    httpSetRouteUploadDir(state->route, path);
    // Publish the absolute path: a CGI program runs in its script's directory, where the relative form does not resolve
    httpSetRouteVar(state->route, "UPLOAD_DIR", path);
    return 0;
}


/*
    UploadAutoDelete on|off
 */
static int uploadAutoDeleteDirective(MaState *state, cchar *key, cchar *value)
{
    bool on;

    if (!maTokenize(state, value, "%B", &on)) {
        return MPR_ERR_BAD_SYNTAX;
    }
    httpSetRouteAutoDelete(state->route, on);
    return 0;
}
#endif


#if ME_HTTP_WEB_SOCKETS
/*
    WebSocketsOrigin origin[,origin...]|*
 */
static int webSocketsOriginDirective(MaState *state, cchar *key, cchar *value)
{
    httpSetRouteWebSocketsOrigin(state->route, value);
    return 0;
}


static int webSocketsProtocolDirective(MaState *state, cchar *key, cchar *value)
{
    state->route->webSocketsProtocol = sclone(value);
    return 0;
}


static int webSocketsPingDirective(MaState *state, cchar *key, cchar *value)
{
    state->route->webSocketsPingPeriod = httpGetTicks(value);
    return 0;
}
#endif


/*
    Recognized platform, CPU, and profile names for conditional blocks.
 */
static cchar *platformNames[] = {
    "aix", "bsdi", "cygwin", "ecos", "freebsd", "freertos", "hpux", "linux", "macosx", "msdos", "netbsd",
    "netware", "openbsd", "os2", "qnx", "solaris", "tidsp", "vms", "vxworks", "windows",
    "alpha", "arm", "arm64", "ia64", "mips", "mips64", "ppc", "ppc64", "riscv", "riscv64", "sh", "sparc",
    "x64", "x86", "xtensa",
    "debug", "dev", "prod", "release", "ME_DEBUG",
    0
};


static bool isPlatformName(cchar *key)
{
    cchar **cp;

    for (cp = platformNames; *cp; cp++) {
        if (scaselessmatch(key, *cp)) {
            return 1;
        }
    }
    return 0;
}


/*
    Return 1 or 0 for known conditions; reject unknown names with MPR_ERR_BAD_SYNTAX.
 */
static int conditionalDefinition(MaState *state, cchar *key)
{
    cchar *arch, *os, *platform, *profile;
    int   result, not;

    platform = HTTP->platform;
    result = 0;
    not = (*key == '!') ? 1 : 0;
    if (not) {
        for (++key; isspace((uchar) * key); key++) {
        }
    }
    httpParsePlatform(platform, &os, &arch, &profile);

    if (scaselessmatch(key, arch)) {
        result = 1;

    } else if (scaselessmatch(key, os)) {
        result = 1;

    } else if (scaselessmatch(key, profile)) {
        result = 1;

    } else if (scaselessmatch(key, platform)) {
        result = 1;

#if ME_DEBUG
    } else if (scaselessmatch(key, "ME_DEBUG")) {
        result = ME_DEBUG;
#endif

    } else if (scaselessmatch(key, "dynamic")) {
        result = !HTTP->staticLink;

    } else if (scaselessmatch(key, "static")) {
        result = HTTP->staticLink;

    } else if (scaselessmatch(key, "IPv6")) {
        result = mprHasIPv6();

    } else {
        if (scaselessmatch(key, "CGI_MODULE")) {
            result = ME_COM_CGI;

        } else if (scaselessmatch(key, "DIR_MODULE")) {
            result = ME_HTTP_DIR;

#if DEPRECATED || 1
        } else if (scaselessmatch(key, "EJS_MODULE")) {
            result = ME_COM_EJSCRIPT;
#endif
        } else if (scaselessmatch(key, "ESP_MODULE")) {
            result = ME_COM_ESP;

        } else if (scaselessmatch(key, "FAST_MODULE")) {
#if ME_UNIX_LIKE
            result = ME_COM_FAST;
#else
            // FastCGI and proxy are Unix only
            result = 0;
#endif

        } else if (scaselessmatch(key, "PCRE2")) {
            /*
                Regular expressions require a deployer-supplied PCRE2 library. Literal, Alias
                prefix, {token} segment and literal alternation patterns are matched natively and
                need no engine, so most configurations never need this.
             */
            result = ME_COM_PCRE2;

        } else if (scaselessmatch(key, "PHP_MODULE")) {
            result = ME_COM_PHP;

        } else if (scaselessmatch(key, "PROXY_MODULE")) {
#if ME_UNIX_LIKE
            result = ME_COM_PROXY;
#else
            result = 0;
#endif
        } else if (scaselessmatch(key, "SSL_MODULE")) {
            result = ME_COM_SSL;

        } else if (scaselessmatch(key, "TEST_MODULE")) {
            result = ME_COM_TEST;

        } else if (scaselessmatch(key, "TEST_WEBSOCKETS_MODULE")) {
            result = ME_COM_TEST_WEBSOCKETS;

        } else if (scaselessmatch(key, "BASIC")) {
            result = ME_HTTP_BASIC;
        } else if (scaselessmatch(key, "CACHE")) {
            result = ME_HTTP_CACHE;
        } else if (scaselessmatch(key, "DEFENSE")) {
            result = ME_HTTP_DEFENSE;
        } else if (scaselessmatch(key, "DIGEST")) {
            result = ME_HTTP_DIGEST;
        } else if (scaselessmatch(key, "DIR")) {
            result = ME_HTTP_DIR;
        } else if (scaselessmatch(key, "HTTP2")) {
            result = ME_HTTP_HTTP2;
        } else if (scaselessmatch(key, "PAM")) {
            result = ME_COMPILER_HAS_PAM && ME_HTTP_PAM;
        } else if (scaselessmatch(key, "UPLOAD")) {
            result = ME_HTTP_UPLOAD;
        } else if (scaselessmatch(key, "WEB_SOCKETS")) {
            result = ME_HTTP_WEB_SOCKETS;

        } else if (!isPlatformName(key)) {
            mprLog("error appweb config", 0, "Unknown condition \"%s\". At line %d in %s", key,
                   state->lineNumber, state->filename);
            return MPR_ERR_BAD_SYNTAX;
        }
    }
    return (not) ? !result : result;
}


/*
    Tokenizes a line using %formats. Mandatory tokens can be specified with %. Optional tokens are specified with ?.
    Supported tokens:
        %B - Boolean. Parses: on/off, true/false, yes/no.
        %N - Number. Parses numbers in base 10.
        %S - String. Removes quotes.
        %T - Template String. Removes quotes and expand ${PathVars}
        %P - Path string. Removes quotes and expands ${PathVars}. Resolved relative to route->home.
        %W - Parse words into a list
        %! - Optional negate. Set value to HTTP_ROUTE_NOT present, otherwise zero.
 */
PUBLIC bool maTokenize(MaState *state, cchar *line, cchar *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    if (!httpTokenizev(state->route, line, fmt, ap)) {
        mprLog("error appweb config", 0, "Bad \"%s\" directive at line %d in %s, line: %s %s",
               state->key, state->lineNumber, state->filename, state->key, line);
        va_end(ap);
        return 0;
    }
    va_end(ap);
    return 1;
}


static int addCondition(MaState *state, cchar *name, cchar *details, int flags)
{
    if (httpAddRouteCondition(state->route, name, details, flags) < 0) {
        mprLog("error appweb config", 0, "Bad \"%s\" directive at line %d in %s, line: %s %s",
               state->key, state->lineNumber, state->filename, state->key, details);
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


static int addUpdate(MaState *state, cchar *name, cchar *details, int flags)
{
    if (httpAddRouteUpdate(state->route, name, details, flags) < 0) {
        mprLog("error appweb config", 0, "Bad \"%s\" directive at line %d in %s, line: %s %s %s",
               state->key, state->lineNumber, state->filename, state->key, name, details);
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


static int setTarget(MaState *state, cchar *name, cchar *details)
{
    if (httpSetRouteTarget(state->route, name, details) < 0) {
        mprLog("error appweb config", 0, "Bad \"%s\" directive at line %d in %s, line: %s %s %s",
               state->key, state->lineNumber, state->filename, state->key, name, details);
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


/*
    This is used to create the outermost state only
 */
static MaState *createState(void)
{
    MaState   *state;
    HttpHost  *host;
    HttpRoute *route;

    host = httpGetDefaultHost();
    route = httpGetDefaultRoute(host);

    if ((state = mprAllocObj(MaState, manageState)) == 0) {
        return 0;
    }
    state->top = state;
    state->current = state;
    state->host = host;
    state->route = route;
    state->enabled = 1;
    state->lineNumber = 0;
    state->auth = state->route->auth;
    state->inheritedSsl = mprCreateList(0, 0);
    return state;
}


PUBLIC MaState *maPushState(MaState *prev)
{
    MaState *state;

    if ((state = mprAllocObj(MaState, manageState)) == 0) {
        return 0;
    }
    state->top = prev->top;
    state->prev = prev;
    state->flags = prev->flags;
    state->host = prev->host;
    state->route = prev->route;
    state->lineNumber = prev->lineNumber;
    state->enabled = prev->enabled;
    state->filename = prev->filename;
    state->configDir = prev->configDir;
    state->file = prev->file;
    state->data = prev->data;
    state->auth = state->route->auth;
    state->top->current = state;
    return state;
}


PUBLIC int maCheckBlockClose(MaState *state, cchar *key)
{
    if (state->prev == 0 || state->block == 0) {
        mprLog("error appweb config", 0, "Too many closing blocks. At line %d in %s", state->lineNumber,
               state->filename);
        return MPR_ERR_BAD_SYNTAX;
    }
    if (!scaselessmatch(key + 2, state->block)) {
        mprLog("error appweb config", 0, "Mismatched block end \"%s>\" closes \"<%s\". At line %d in %s",
               key, state->block, state->lineNumber, state->filename);
        return MPR_ERR_BAD_SYNTAX;
    }
    return 0;
}


PUBLIC MaState *maPopState(MaState *state)
{
    if (state->prev == 0) {
        mprLog("error appweb config", 0, "Too many closing blocks. At line %d in %s", state->lineNumber,
               state->filename);
        return state;
    }
    state->prev->lineNumber = state->lineNumber;
    state = state->prev;
    state->top->current = state;
    return state;
}


static void manageState(MaState *state, int flags)
{
    if (flags & MPR_MANAGE_MARK) {
        mprMark(state->host);
        mprMark(state->auth);
        mprMark(state->route);
        mprMark(state->file);
        mprMark(state->key);
        mprMark(state->configDir);
        mprMark(state->filename);
        mprMark(state->endpoints);
        mprMark(state->block);
        mprMark(state->prev);
        mprMark(state->top);
        mprMark(state->current);
        mprMark(state->data);
        mprMark(state->inheritedSsl);
    }
}


static int configError(MaState *state, cchar *key)
{
    mprLog("error appweb config", 0, "Error in directive \"%s\", at line %d in %s", key, state->lineNumber,
           state->filename);
    return MPR_ERR_BAD_SYNTAX;
}


/*
    Get the directive and value details. Return key and *valuep.
 */
static char *getDirective(char *line, char **valuep)
{
    char  *key, *value;
    ssize len;

    assert(line);
    assert(valuep);

    *valuep = 0;
    /*
        Use stok instead of ssplit to skip leading white space
     */
    if ((key = stok(line, " \t", &value)) == 0) {
        return 0;
    }
    key = strim(key, " \t\r\n>", MPR_TRIM_END);
    if (value) {
        value = strim(value, " \t\r\n>", MPR_TRIM_END);
        /*
            Trim quotes if wrapping the entire value and no spaces. Preserve embedded quotes and leading/trailing ""
               etc.
         */
        len = slen(value);
        if (*value == '\"' && value[len - 1] == '"' && len > 2 && value[1] != '\"' && !strpbrk(value, " \t")) {
            /*
                Cannot strip quotes if multiple args are quoted, only if one single arg is quoted
             */
            if (schr(&value[1], '"') == &value[len - 1]) {
                value = snclone(&value[1], len - 2);
            }
        }
        *valuep = value;
    }
    return key;
}


PUBLIC char *maGetNextArg(char *s, char **tok)
{
    char *etok;
    int  quoted;

    if (s == 0) {
        return 0;
    }
    for (; isspace((uchar) * s); s++) {
    }

    for (quoted = 0, etok = s; *etok; etok++) {
        if (*etok == '\'' || *etok == '"') {
            quoted = !quoted;
        } else if (isspace((uchar) * etok) && !quoted && (etok > s && etok[-1] != '\\')) {
            break;
        }
    }
    if (*s == '\'' || *s == '"') {
        s++;
        if (etok > s && (etok[-1] == '\'' || etok[-1] == '"')) {
            etok--;
        }
    }
    if (*etok == '\0') {
        etok = NULL;
    } else {
        *etok++ = '\0';
        for (; isspace((uchar) * etok); etok++) {
        }
    }
    *tok = etok;
    return s;
}


PUBLIC int maWriteAuthFile(HttpAuth *auth, char *path)
{
    MprFile  *file;
    MprKey   *kp, *ap;
    HttpRole *role;
    HttpUser *user;
    char     *tempFile;

    tempFile = mprGetTempPath(mprGetPathDir(path));
    if ((file = mprOpenFile(tempFile, O_CREAT | O_TRUNC | O_WRONLY | O_TEXT, 0444)) == 0) {
        mprLog("error appweb config", 0, "Cannot open %s", tempFile);
        return MPR_ERR_CANT_OPEN;
    }
    mprWriteFileFmt(file, "#\n#   %s - Authorization data\n#\n\n", mprGetPathBase(path));

    for (ITERATE_KEY_DATA(auth->roles, kp, role)) {
        mprWriteFileFmt(file, "Role %s", kp->key);
        for (ITERATE_KEYS(role->abilities, ap)) {
            mprWriteFileFmt(file, " %s", ap->key);
        }
        mprPutFileChar(file, '\n');
    }
    mprPutFileChar(file, '\n');
    for (ITERATE_KEY_DATA(auth->userCache, kp, user)) {
        mprWriteFileFmt(file, "User %s %s %s", user->name, user->password, mprHashKeysToString(user->roles, ", "));
        mprPutFileChar(file, '\n');
    }
    mprCloseFile(file);
    unlink(path);
    if (rename(tempFile, path) < 0) {
        mprLog("error appweb config", 0, "Cannot create new %s", path);
        return MPR_ERR_CANT_WRITE;
    }
    return 0;
}


PUBLIC void maAddDirective(cchar *directive, MaDirective proc)
{
    if (!directives) {
        parseInit();
    }
    mprAddKey(directives, directive, proc);
}


static int parseInit(void)
{
    if (directives) {
        return 0;
    }
    directives = mprCreateHash(-1, MPR_HASH_STATIC_VALUES | MPR_HASH_CASELESS | MPR_HASH_STABLE);
    mprAddRoot(directives);

    maAddDirective("Action", actionDirective);
    maAddDirective("AddLanguageSuffix", addLanguageSuffixDirective);
    maAddDirective("AddLanguageDir", addLanguageDirDirective);
    maAddDirective("AddFilter", addFilterDirective);
    maAddDirective("AddInputFilter", addInputFilterDirective);
    maAddDirective("AddHandler", addHandlerDirective);
    maAddDirective("AddOutputFilter", addOutputFilterDirective);
    maAddDirective("AddType", addTypeDirective);
    maAddDirective("Alias", aliasDirective);
    maAddDirective("Allow", allowDirective);
    maAddDirective("AuthAutoLogin", authAutoLoginDirective);
    maAddDirective("AuthDigestQop", authDigestQopDirective);
    maAddDirective("AuthType", authTypeDirective);
    maAddDirective("AuthRealm", authRealmDirective);
    maAddDirective("AuthStore", authStoreDirective);
    maAddDirective("AutoFinalize", autoFinalize);
    maAddDirective("Cache", cacheDirective);
    maAddDirective("CanonicalName", canonicalNameDirective);
    maAddDirective("CgiEscape", cgiEscapeDirective);
    maAddDirective("CgiPrefix", cgiPrefixDirective);
    maAddDirective("CharSet", charSetDirective);
    maAddDirective("Chroot", chrootDirective);
    maAddDirective("Condition", conditionDirective);
    maAddDirective("CoreDumps", coreDumpsDirective);
    maAddDirective("CrossOrigin", crossOriginDirective);
    maAddDirective("DefaultLanguage", defaultLanguageDirective);
    maAddDirective("Deny", denyDirective);
    maAddDirective("DirectoryIndex", directoryIndexDirective);
    maAddDirective("Documents", documentsDirective);
    maAddDirective("<Directory", directoryDirective);
    maAddDirective("</Directory", closeDirective);
    maAddDirective("<else", elseDirective);
    maAddDirective("ErrorDocument", errorDocumentDirective);
    maAddDirective("ErrorLog", errorLogDirective);
    maAddDirective("ExitTimeout", exitTimeoutDirective);
    maAddDirective("FollowSymlinks", followSymlinksDirective);
    maAddDirective("GroupAccount", groupAccountDirective);
    maAddDirective("Header", headerDirective);
    maAddDirective("Home", homeDirective);
    maAddDirective("Http2", http2Directive);
    maAddDirective("Http2Cleartext", http2CleartextDirective);
    maAddDirective("<If", ifDirective);
    maAddDirective("</If", closeDirective);
    maAddDirective("IgnoreEncodingErrors", ignoreEncodingErrorsDirective);
    maAddDirective("InactivityTimeout", inactivityTimeoutDirective);
    maAddDirective("Include", includeDirective);
    maAddDirective("IncludeOptional", includeDirective);
    maAddDirective("LimitCache", limitCacheDirective);
    maAddDirective("LimitCacheItem", limitCacheItemDirective);
    maAddDirective("LimitChunk", limitChunkDirective);
    maAddDirective("LimitClients", limitClientsDirective);
    maAddDirective("LimitConnections", limitConnectionsDirective);
    maAddDirective("LimitConnectionsPerClient", limitConnectionsPerClientDirective);
    maAddDirective("LimitFiles", limitFilesDirective);
    maAddDirective("LimitFrame", limitFrameDirective);
    maAddDirective("LimitKeepAlive", limitKeepAliveDirective);
    maAddDirective("LimitMemory", limitMemoryDirective);
    maAddDirective("LimitPacket", limitPacketDirective);
    maAddDirective("LimitProcesses", limitProcessesDirective);
    maAddDirective("LimitRequestsPerClient", limitRequestsPerClientDirective);
    maAddDirective("LimitRequestBody", limitRequestBodyDirective);
    maAddDirective("LimitRequestForm", limitRequestFormDirective);
    maAddDirective("LimitRequestFormCount", limitRequestFormCountDirective);
    maAddDirective("LimitRequestHeaderLines", limitRequestHeaderLinesDirective);
    maAddDirective("LimitRequestHeader", limitRequestHeaderDirective);
    maAddDirective("LimitResponseBody", limitResponseBodyDirective);
    maAddDirective("LimitSessions", limitSessionsDirective);
    maAddDirective("LimitStreams", limitStreamsDirective);
    maAddDirective("LimitUri", limitUriDirective);
    maAddDirective("LimitUpload", limitUploadDirective);
    maAddDirective("LimitRanges", limitRangesDirective);
    maAddDirective("LimitUploadParts", limitUploadPartsDirective);
    maAddDirective("LimitWindow", limitWindowDirective);
    maAddDirective("LimitWorkers", limitWorkersDirective);
    maAddDirective("Listen", listenDirective);
    maAddDirective("ListenSecure", listenSecureDirective);
    maAddDirective("LogRoutes", logRoutesDirective);
    maAddDirective("LoadModulePath", loadModulePathDirective);
    maAddDirective("LoadModule", loadModuleDirective);
    maAddDirective("MakeDir", makeDirDirective);
    maAddDirective("Map", mapDirective);
    maAddDirective("MemoryPolicy", memoryPolicyDirective);
    maAddDirective("Methods", methodsDirective);
    maAddDirective("MinWorkers", minWorkersDirective);
    maAddDirective("Monitor", monitorDirective);
    maAddDirective("Order", orderDirective);
    maAddDirective("Param", paramDirective);
    maAddDirective("Prefix", prefixDirective);
    maAddDirective("PreserveFrames", preserveFramesDirective);
    maAddDirective("Redirect", redirectDirective);
    maAddDirective("RequestHeader", requestHeaderDirective);
    maAddDirective("RequestParseTimeout", requestParseTimeoutDirective);
    maAddDirective("RequestTimeout", requestTimeoutDirective);
    maAddDirective("Require", requireDirective);
    maAddDirective("<Reroute", rerouteDirective);
    maAddDirective("</Reroute", closeDirective);
    maAddDirective("Reset", resetDirective);
    maAddDirective("Role", roleDirective);
    maAddDirective("<Route", routeDirective);
    maAddDirective("</Route", closeDirective);
    maAddDirective("ScriptAlias", scriptAliasDirective);
    maAddDirective("ServerName", serverNameDirective);
    maAddDirective("SessionCookie", sessionCookieDirective);
    maAddDirective("SessionTimeout", sessionTimeoutDirective);
    maAddDirective("ServeSensitiveFiles", serveSensitiveFilesDirective);
    maAddDirective("Set", setDirective);
    maAddDirective("SetConnector", setConnectorDirective);
    maAddDirective("SetHandler", setHandlerDirective);
    maAddDirective("ShowErrors", showErrorsDirective);
    maAddDirective("Source", sourceDirective);

#if ME_HTTP_DEFENSE
    maAddDirective("Defense", defenseDirective);
#endif
#if ME_COM_SSL
    maAddDirective("SSLCACertificateFile", sslCaCertificateFileDirective);
    maAddDirective("SSLCACertificatePath", sslCaCertificatePathDirective);
    maAddDirective("SSLCARevocationCheck", sslCaRevocationCheckDirective);
    maAddDirective("SSLCARevocationFile", sslCaRevocationFileDirective);
    maAddDirective("SSLCertificateFile", sslCertificateFileDirective);
    maAddDirective("SSLCertificateKeyFile", sslCertificateKeyFileDirective);
    maAddDirective("SSLCipherSuite", sslCipherSuiteDirective);
    maAddDirective("SSLPreload", sslPreload);
    maAddDirective("SSLProtocol", sslProtocolDirective);
    maAddDirective("SSLVerifyClient", sslVerifyClientDirective);
    maAddDirective("SSLVerifyIssuer", sslVerifyIssuerDirective);
    maAddDirective("SSLVerifyDepth", sslVerifyDepthDirective);
    maAddDirective("SSLEngine", sslEngine);
#endif

    maAddDirective("Stealth", stealthDirective);
    maAddDirective("StreamInput", streamInputDirective);
    maAddDirective("Target", targetDirective);
    maAddDirective("Template", templateDirective);
    maAddDirective("ThreadStack", threadStackDirective);
    maAddDirective("Trace", traceDirective);
    maAddDirective("TraceLog", traceLogDirective);
    maAddDirective("TypesConfig", typesConfigDirective);
    maAddDirective("Update", updateDirective);
    maAddDirective("UnloadModule", unloadModuleDirective);
#if ME_HTTP_UPLOAD
    maAddDirective("UploadAutoDelete", uploadAutoDeleteDirective);
    maAddDirective("UploadDir", uploadDirDirective);
#endif
    maAddDirective("User", userDirective);
    maAddDirective("UserAccount", userAccountDirective);
    maAddDirective("<VirtualHost", virtualHostDirective);
    maAddDirective("</VirtualHost", closeVirtualHostDirective);
    maAddDirective("XSRF", xsrfDirective);

#if ME_HTTP_WEB_SOCKETS
    maAddDirective("LimitWebSockets", limitWebSocketsDirective);
    maAddDirective("LimitWebSocketsMessage", limitWebSocketsMessageDirective);
    maAddDirective("LimitWebSocketsFrame", limitWebSocketsFrameDirective);
    maAddDirective("LimitWebSocketsPacket", limitWebSocketsPacketDirective);
    maAddDirective("WebSocketsOrigin", webSocketsOriginDirective);
    maAddDirective("WebSocketsProtocol", webSocketsProtocolDirective);
    maAddDirective("WebSocketsPing", webSocketsPingDirective);
#endif

#if ME_HTTP_DIR
    maAddDirective("IndexOrder", indexOrderDirective);
    maAddDirective("IndexOptions", indexOptionsDirective);
    maAddDirective("Options", optionsDirective);
#endif
    /*
        Fixes
     */
    maAddDirective("FixDotNetDigestAuth", fixDotNetDigestAuth);

#if DEPRECATE || 1
    maAddDirective("LimitBuffer", limitPacketDirective);
#endif
    return 0;
}


/*
    Load a module. Returns 0 if the modules is successfully loaded (may have already been loaded).
 */
PUBLIC int maLoadModule(cchar *name, cchar *libname)
{
    MprModule *module;
    cchar     *entry, *path;

    if (smatch(name, "phpHandler")) {
        name = "php";
    }
    if ((module = mprLookupModule(name)) != 0) {
        return 0;
    }
    path = libname ? libname : sjoin("libmod_", name, ME_SHOBJ, NULL);
    entry = sfmt("http%sInit", stitle(name));
    module = mprCreateModule(name, path, entry, HTTP);
    if (mprLoadModule(module) < 0) {
        return MPR_ERR_CANT_CREATE;
    }
    return 0;
}

/*
    Copyright (c) Embedthis Pty Ltd. All Rights Reserved.
    This software is distributed under a commercial license. Consult the LICENSE.md
    distributed with this software for full details and copyrights.
 */
