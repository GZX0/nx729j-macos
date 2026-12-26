// SPDX-License-Identifier: BSD-2-Clause-Patent
// Manual, foreground relay for the NX729J single-port ACM device.
// Each open must block for a fresh DTR session. A hangup returns EOF.
// No shell or network listener. Both streams go to the local sshd only.
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

struct stream {
    unsigned char buffer[8192];
    size_t first, remaining;
};

static int nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL);
    return flags != -1 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

// One pending block per direction. A busy receiver cannot block the
// opposite direction, and the kernel never has to drop excess bytes.
static int relay(int device, int sock, int seconds) {
    const int fd[] = {device, sock};
    const int maxfd = device > sock ? device : sock;
    struct stream q[2] = {0};
    if (maxfd >= FD_SETSIZE || !nonblocking(device) || !nonblocking(sock)) return -1;
    for (;;) {
        fd_set reads, writes;
        FD_ZERO(&reads);
        FD_ZERO(&writes);
        for (int i = 0; i < 2; ++i) {
            if (q[i].remaining) FD_SET(fd[1 - i], &writes);
            else FD_SET(fd[i], &reads);
        }
        struct timeval tv = {seconds, 0};
        int count = select(maxfd + 1, &reads, &writes, NULL, &tv);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return -1;
        for (int i = 0; i < 2; ++i) {
            struct stream *p = &q[i];
            int sending = p->remaining != 0;
            int f = fd[sending ? 1 - i : i];
            if (sending ? !FD_ISSET(f, &writes) : !FD_ISSET(f, &reads)) continue;
            ssize_t n = sending ? write(f, p->buffer + p->first, p->remaining)
                                : read(f, p->buffer, sizeof p->buffer);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
            // Closing a DTR session invalidates both directions. Never
            // carry a tail of a previous stream to the next device open.
            if (n < 0) {
                // Both OpenSSH's key scan and the COM driver may hang
                // up immediately after the key exchange.
                if (errno == ECONNRESET || errno == EPIPE) return 0;
                return -1;
            }
            if (n == 0) return sending ? -1 : 0;
            if (sending) {
                p->first += (size_t)n;
                p->remaining -= (size_t)n;
            } else {
                p->first = 0;
                p->remaining = (size_t)n;
            }
        }
    }
}

static int session(unsigned index) {
    struct stat info;
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(22);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#ifdef __APPLE__
    addr.sin_len = sizeof addr;
#endif
    // Do not make an outbound connection until a host actually opens ACM.
    alarm(index == 0 ? 120 : 20);
    int device = open("/dev/nx729j-acm", O_RDWR | O_NOCTTY | O_NOFOLLOW | O_CLOEXEC);
    if (device < 0) return -1;
    int sock = -1, result = -1;
    if (fstat(device, &info) == 0 && S_ISCHR(info.st_mode)) {
        sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock >= 0 && !connect(sock, (struct sockaddr *)&addr, sizeof addr)) {
            alarm(index == 0 ? 15 : 0);
            result = relay(device, sock, index == 0 ? 12 : 900);
        }
    }
    alarm(0);
    if (sock >= 0) close(sock);
    close(device);
    return result;
}

int main(int argc, char **argv) {
    (void)argv;
    if (argc != 1) return 2;
    signal(SIGPIPE, SIG_IGN);
    puts("Waiting for USB SSH host key check and one login. Press Ctrl-C to stop.");
    for (unsigned i = 0; i < 2; ++i) {
        if (session(i) != 0) {
            fputs("USB SSH stopped. Check the ACM device and Remote Login.\n", stderr);
            return 1;
        }
    }
    return 0;
}
