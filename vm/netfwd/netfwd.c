/*
 * netfwd: the way out of a QwO sandbox box whose network has a scope (python/netscope.py).
 *
 *     netfwd PORT SOCKET -- PROGRAM [ARGS...]
 *
 * The box has no network of its own. QwO relays its proxy into the box as a Unix socket (SOCKET);
 * netfwd listens on 127.0.0.1:PORT, passes every connection to that socket, and runs PROGRAM. The
 * proxy, on the Mac, decides what each connection may reach. netfwd stops when PROGRAM's process
 * ends (it is the box's main process), so it never outlives the run.
 *
 * Built static, for Linux (arm64 and x86-64), by vm/netfwd/build.sh. Plain C and POSIX only.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static void die(const char *what) {
    fprintf(stderr, "netfwd: %s: %s\n", what, strerror(errno));
    exit(111);
}

static int write_all(int fd, const char *buf, ssize_t n) {
    while (n > 0) {
        ssize_t w = write(fd, buf, (size_t)n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        buf += w;
        n -= w;
    }
    return 0;
}

static void splice_both(int a, int b) {
    char buf[65536];
    struct pollfd p[2] = {{a, POLLIN, 0}, {b, POLLIN, 0}};
    for (;;) {
        if (poll(p, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        for (int i = 0; i < 2; i++) {
            if (!(p[i].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
            ssize_t n = read(p[i].fd, buf, sizeof buf);
            if (n <= 0)
                return;
            if (write_all(p[1 - i].fd, buf, n) < 0)
                return;
        }
    }
}

static void serve(int listener, const char *path) {
    signal(SIGCHLD, SIG_IGN);                     /* no zombies from the connections */
    for (;;) {
        int c = accept(listener, NULL, NULL);
        if (c < 0) {
            if (errno == EINTR)
                continue;
            die("accept");
        }
        pid_t pid = fork();
        if (pid == 0) {
            close(listener);
            int u = socket(AF_UNIX, SOCK_STREAM, 0);
            struct sockaddr_un addr;
            memset(&addr, 0, sizeof addr);
            addr.sun_family = AF_UNIX;
            strncpy(addr.sun_path, path, sizeof addr.sun_path - 1);
            if (u < 0 || connect(u, (struct sockaddr *)&addr, sizeof addr) < 0) {
                static const char refused[] =
                    "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 34\r\nConnection: close\r\n\r\n"
                    "QwO: the network proxy is gone.\r\n";
                write_all(c, refused, sizeof refused - 1);
                _exit(1);
            }
            splice_both(c, u);
            _exit(0);
        }
        close(c);
    }
}

int main(int argc, char **argv) {
    if (argc < 5 || strcmp(argv[3], "--") != 0) {
        fprintf(stderr, "usage: netfwd PORT SOCKET -- PROGRAM [ARGS...]\n");
        return 2;
    }
    int port = atoi(argv[1]);
    const char *path = argv[2];
    if (port <= 0 || port > 65535 || strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
        fprintf(stderr, "netfwd: bad port or socket path\n");
        return 2;
    }
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0)
        die("socket");
    int one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in in;
    memset(&in, 0, sizeof in);
    in.sin_family = AF_INET;
    in.sin_port = htons((unsigned short)port);
    in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, (struct sockaddr *)&in, sizeof in) < 0)
        die("bind 127.0.0.1");
    if (listen(listener, 64) < 0)
        die("listen");

    pid_t main_pid = getpid();
    pid_t server = fork();
    if (server < 0)
        die("fork");
    if (server == 0) {
        /* The forwarder: it goes when the program does. */
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != main_pid)
            _exit(0);
        serve(listener, path);
        _exit(0);
    }
    close(listener);
    execvp(argv[4], argv + 4);
    fprintf(stderr, "netfwd: can't run %s: %s\n", argv[4], strerror(errno));
    return 127;
}
