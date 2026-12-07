/*
    launch-stdio-fds.tst.c - maLaunchProgram starts a program with descriptors 0-2 open.

    The program is this test binary run with --child, which reports what it finds on descriptors 0-2 before it
    opens anything. Unused stdio must be /dev/null, and a stdin descriptor that is already 0 must survive exec.
 */

#include "testme.h"
#define ME_COM_FAST 1
/* Match the generated product build: these switches affect the Http structure layout. */
#define ME_HTTP_HTTP2 1
#define ME_HTTP_WEB_SOCKETS 1
#include "appweb.h"

#if ME_UNIX_LIKE
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

static char fdKind(int fd)
{
    struct stat info;

    if (fcntl(fd, F_GETFD) < 0 || fstat(fd, &info) < 0) {
        return 'x';
    }
    if (S_ISSOCK(info.st_mode)) {
        return 's';
    }
    if (S_ISCHR(info.st_mode)) {
        return 'c';
    }
    return 'o';
}

//  Child: write one letter per descriptor: x closed, s socket, c character device, o other
static int child(cchar *path)
{
    char kinds[4];
    int  fd;

    kinds[0] = fdKind(0);
    kinds[1] = fdKind(1);
    kinds[2] = fdKind(2);
    kinds[3] = '\n';
    if ((fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600)) < 0) {
        return 1;
    }
    if (write(fd, kinds, sizeof(kinds)) < 0) {
        return 1;
    }
    close(fd);
    return 0;
}

//  Launch the child and copy its report into kinds. MPR memory is not held: the collector does not scan the stack.
static void launch(int stdinFd, cchar *path, char *kinds, size_t size)
{
    cchar *argv[4], *envp[2], *preload;
    char  *result, preloadVar[1024];
    int   pid, status, execErrno;

    kinds[0] = '\0';

    argv[0] = mprGetAppPath();
    argv[1] = "--child";
    argv[2] = path;
    argv[3] = NULL;
    //  A sanitized build loads its runtime by LD_PRELOAD, and the child is this same binary
    envp[0] = NULL;
    if ((preload = getenv("LD_PRELOAD")) != NULL && snprintf(preloadVar, sizeof(preloadVar), "LD_PRELOAD=%s",
            preload) < (int) sizeof(preloadVar)) {
        envp[0] = preloadVar;
    }
    envp[1] = NULL;
    unlink(path);

    pid = maLaunchProgram(argv[0], argv, envp, stdinFd, 0, &execErrno);
    ttrue(pid > 0, "launch the child");
    if (pid <= 0) {
        return;
    }
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if ((result = mprReadPathContents(path, NULL)) != NULL) {
        scopy(kinds, (ssize) size, result);
    }
    unlink(path);
}

static void unusedStdio(cchar *path)
{
    char kinds[8];

    launch(-1, path, kinds, sizeof(kinds));
    tmatch(kinds, "ccc\n", "stdin, stdout and stderr are /dev/null");
}

/*
    A server whose stdin was closed can hold its listening socket on descriptor 0. That descriptor is
    close-on-exec, and must still reach the program as its stdin.
 */
static void stdinOnZero(cchar *path)
{
    char kinds[8];
    int  saved, sock;

    saved = dup(0);
    sock = socket(AF_INET, SOCK_STREAM, 0);
    ttrue(saved >= 0 && sock >= 0, "create the stdin socket");
    dup2(sock, 0);
    close(sock);
    fcntl(0, F_SETFD, FD_CLOEXEC);

    launch(0, path, kinds, sizeof(kinds));

    dup2(saved, 0);
    close(saved);
    tmatch(kinds, "scc\n", "stdin is the socket on descriptor 0, stdout and stderr are /dev/null");
}
#endif

int main(int argc, char **argv)
{
#if ME_UNIX_LIKE
    char path[ME_MAX_PATH];

    if (argc == 3 && strcmp(argv[1], "--child") == 0) {
        return child(argv[2]);
    }
    mprCreate(argc, argv, 0);
    scopy(path, sizeof(path), mprGetAbsPath(sfmt("launch-stdio-fds-%d.out", getpid())));
    unusedStdio(path);
    stdinOnZero(path);
    mprDestroy();
#else
    tskip("maLaunchProgram is ME_UNIX_LIKE only");
#endif
    return 0;
}
