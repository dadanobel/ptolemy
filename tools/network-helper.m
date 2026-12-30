/* SPDX-License-Identifier: GPL-2.0-or-later */
#import <Foundation/Foundation.h>
#include "net_stream.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <pwd.h>
#include <errno.h>
#include <uuid/uuid.h>
#include <vmnet/vmnet.h>
/* Development-only helper, explicitly launched by the developer. It owns one
 * vmnet interface and one authenticated stream, never guest memory or disks. */
static volatile sig_atomic_t stopping;
static void stop(int sig) {
    (void)sig;
    stopping = 1;
}
static void wake_pipe(void *p) {
    uint8_t b = 1;
    (void)!write(*(int *)p, &b, 1);
}
/* Sends or receives exactly n bytes on the helper's socket, with a timeout. */
static int exact(int fd, void *data, unsigned n, int output) {
    uint64_t end = (uint64_t)clock_gettime_nsec_np(CLOCK_MONOTONIC) + 5000000000ull;
    while (n && !stopping) {
        uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
        if (now >= end)
            return ETIMEDOUT;
        struct pollfd p = {fd, output ? POLLOUT : POLLIN, 0};
        int k = poll(&p, 1, (int)((end - now + 999999) / 1000000));
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return k ? errno : ETIMEDOUT;
        ssize_t got = output ? send(fd, data, n, MSG_DONTWAIT) : recv(fd, data, n, MSG_DONTWAIT);
        if (got < 0 && (errno == EAGAIN || errno == EINTR))
            continue;
        if (got <= 0)
            return got ? errno : ECONNRESET;
        data = (uint8_t *)data + got;
        n -= (unsigned)got;
    }
    return stopping ? ECANCELED : 0;
}
/* Moves frames between the engine's socket and the vmnet interface until either side closes. */
static int bridge(int fd, PtNetHost *host, int wakefd) {
    PtNetIo io = pt_net_host_io(host);
    PtNetStream stream = {0};
    uint8_t to_host[PT_NET_FRAME], to_client[PT_NET_FRAME];
    int incoming = 0, outgoing = 0;
    while (!stopping && io.link(io.opaque)) {
        int progressed = 0;
        for (unsigned budget = 0; budget < PT_NET_QUEUE; budget++) {
            if (!incoming) {
                incoming = pt_net_stream_receive(fd, &stream, to_host);
                if (incoming < 0)
                    return -incoming;
            }
            if (!incoming)
                break;
            int e = io.send(io.opaque, to_host, (unsigned)incoming);
            if (e == EAGAIN)
                break;
            if (e)
                return e;
            incoming = 0;
            progressed = 1;
        }
        for (unsigned budget = 0; budget < PT_NET_QUEUE; budget++) {
            if (!outgoing) {
                outgoing = io.receive(io.opaque, to_client, sizeof to_client);
                if (outgoing < 0)
                    return -outgoing;
            }
            if (!outgoing)
                break;
            int e = pt_net_stream_send(fd, &stream, to_client, (unsigned)outgoing);
            if (e == EAGAIN || e == EWOULDBLOCK)
                break;
            if (e)
                return e;
            outgoing = 0;
            progressed = 1;
        }
        if (progressed)
            continue;
        struct pollfd p[2] = {{fd, (short)((incoming ? 0 : POLLIN) | (outgoing ? POLLOUT : 0)), 0},
                              {wakefd, POLLIN, 0}};
        if (poll(p, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            return errno;
        }
        if (p[0].revents & (POLLHUP | POLLERR | POLLNVAL))
            return ECONNRESET;
        if (p[1].revents & POLLIN) {
            uint8_t b[256];
            while (read(wakefd, b, sizeof b) > 0) {
            }
        }
    }
    return stopping ? 0 : ENETDOWN;
}
/* Prints the host interfaces vmnet can bridge to, one BSD name per line (needs no privileges). */
static int list_interfaces(void) {
    xpc_object_t list = vmnet_copy_shared_interface_list();
    if (!list)
        return 1;
    for (size_t i = 0; i < xpc_array_get_count(list); i++)
        printf("%s\n", xpc_array_get_string(list, i));
    return 0;
}
/* Whether vmnet offers `name` for bridged mode. */
static int bridgeable(const char *name) {
    xpc_object_t list = vmnet_copy_shared_interface_list();
    if (!list)
        return 0;
    for (size_t i = 0; i < xpc_array_get_count(list); i++)
        if (!strcmp(xpc_array_get_string(list, i), name))
            return 1;
    return 0;
}
/* A token of letters, digits and dashes, 8 to 64 long: safe in a path and a shell word. */
static int plain_token(const char *s, size_t min) {
    size_t n = strlen(s);
    if (n < min || n > 64)
        return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '-'))
            return 0;
    return 1;
}
/* Privileged network helper (run as root for one local user): opens vmnet and serves frames to that user's engine
 * over a private Unix socket. --bridge IF bridges the guest to the host interface IF (en0...) instead of vmnet's
 * shared NAT; --id UUID keeps its MAC address; --name TOKEN puts the socket at /private/var/run/ptolemy-net.TOKEN/control,
 * where the launcher that started the helper looks for it. --list prints the interfaces --bridge takes. */
int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc == 2 && !strcmp(argv[1], "--list"))
            return list_interfaces();
        const char *uid_text = NULL, *bridge_name = NULL, *uuid = NULL, *name = NULL;
        for (int i = 1; i + 1 < argc; i += 2) {
            if (!strcmp(argv[i], "--uid"))
                uid_text = argv[i + 1];
            else if (!strcmp(argv[i], "--bridge"))
                bridge_name = argv[i + 1];
            else if (!strcmp(argv[i], "--id"))
                uuid = argv[i + 1];
            else if (!strcmp(argv[i], "--name"))
                name = argv[i + 1];
            else
                uid_text = NULL, i = argc;
        }
        if (!uid_text || argc % 2 == 0 || geteuid() != 0) {
            fprintf(stderr,
                    "Usage: sudo %s --uid USER_ID [--bridge INTERFACE] [--id UUID] [--name TOKEN]\n       %s --list\n",
                    argv[0], argv[0]);
            return 2;
        }
        char *end;
        unsigned long value = strtoul(uid_text, &end, 10);
        uid_t uid = (uid_t)value;
        if (!*uid_text || *end || !uid || value != uid || !getpwuid(uid)) {
            fprintf(stderr, "A non-root local user is required\n");
            return 2;
        }
        if (bridge_name && (!plain_token(bridge_name, 2) || !bridgeable(bridge_name))) {
            fprintf(stderr, "network helper: %s is not an interface vmnet can bridge to\n", bridge_name);
            return 2;
        }
        uuid_t parsed;
        if (uuid && uuid_parse(uuid, parsed)) {
            fprintf(stderr, "network helper: --id needs a UUID\n");
            return 2;
        }
        if (name && !plain_token(name, 8)) {
            fprintf(stderr, "network helper: --name needs 8 to 64 letters, digits or dashes\n");
            return 2;
        }
        struct sigaction sa = {0};
        sa.sa_handler = stop;
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGHUP, &sa, NULL);
        int error = 0, listener = -1, client = -1, pipefd[2] = {-1, -1};
        PtNetHost *host = NULL;
        uint8_t mac[6];
        char directory[128] = "/private/var/run/ptolemy-net.XXXXXX",
             path[sizeof(((struct sockaddr_un *)0)->sun_path)] = {0};
        if (name) {
            snprintf(directory, sizeof directory, "/private/var/run/ptolemy-net.%s", name);
            if (mkdir(directory, 0700)) {
                perror("network helper directory");
                return 1;
            }
        } else if (!mkdtemp(directory)) {
            perror("network helper directory");
            return 1;
        }
        if (chmod(directory, 0711) || snprintf(path, sizeof path, "%s/control", directory) >= (int)sizeof path) {
            error = errno ? errno : ENAMETOOLONG;
            goto done;
        }
        if (pipe(pipefd)) {
            error = errno;
            goto done;
        }
        for (unsigned k = 0; k < 2; k++)
            if (fcntl(pipefd[k], F_SETFL, O_NONBLOCK) || fcntl(pipefd[k], F_SETFD, FD_CLOEXEC)) {
                error = errno;
                goto done;
            }
        host = pt_net_host_open_bridged(bridge_name, uuid, NULL, NULL, mac, &error);
        if (host)
            fprintf(stderr, "network helper: vmnet %s%s\n", bridge_name ? "bridged to " : "shared", bridge_name ? bridge_name : "");
        if (!host)
            goto done;
        pt_net_host_notify(host, wake_pipe, &pipefd[1]);
        listener = socket(AF_UNIX, SOCK_STREAM, 0);
        if (listener < 0) {
            error = errno;
            goto done;
        }
        struct sockaddr_un address = {.sun_family = AF_UNIX};
        strcpy(address.sun_path, path);
        if (bind(listener, (struct sockaddr *)&address, sizeof address) || chown(path, uid, (gid_t)-1) ||
            chmod(path, 0600) || listen(listener, 1)) {
            error = errno;
            goto done;
        }
        printf("Network helper ready. Launch Ptolemy as your normal user with:\n  --network-socket %s\n", path);
        fflush(stdout);
        /* Engines one after another on the same vmnet interface (the same MAC, so the guest keeps its DHCP lease): the
         * first within 2 minutes; after one leaves, the next within PT_NET_LINGER seconds (180) - a restarted guest's
         * engine re-executes itself with this socket, and the launcher starts the next step or the next run with it
         * too, without asking for the password again. Then the helper stops, and with it the interface. */
        int linger_ms = 180000;
        {
            const char *v = getenv("PT_NET_LINGER");
            if (v && atoi(v) > 0 && atoi(v) <= 3600)
                linger_ms = atoi(v) * 1000;
        }
        for (unsigned served = 0; !stopping;) {
            struct pollfd p = {listener, POLLIN, 0};
            int ready = poll(&p, 1, served ? linger_ms : 120000);
            if (ready < 0 && errno == EINTR)
                continue;
            if (ready <= 0) {
                error = ready ? errno : served ? 0 : ETIMEDOUT;
                break;
            }
            client = accept(listener, NULL, NULL);
            if (client < 0) {
                if (errno == EINTR || errno == ECONNABORTED)
                    continue;
                error = errno;
                break;
            }
            uid_t peer;
            gid_t group;
            int one = 1, e = 0;
            uint8_t hello[12], reply[16] = {'P', 'T', 'N', 'E', 'T', '2'};
            if (getpeereid(client, &peer, &group) || peer != uid)
                e = EACCES; /* someone else: refused, the helper waits on */
            else if (fcntl(client, F_SETFL, O_NONBLOCK) || fcntl(client, F_SETFD, FD_CLOEXEC) ||
                     setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one))
                e = errno;
            else if (!(e = exact(client, hello, sizeof hello, 0)) && memcmp(hello, "PTNET2\0\0", 8))
                e = EPROTO;
            if (!e) {
                memcpy(reply + 6, mac, 6);
                pt_write_le(reply + 12, 4, 1500);
                e = exact(client, reply, sizeof reply, 1);
            }
            if (!e) {
                served++;
                fprintf(stderr, "network helper: engine %u connected\n", served);
                e = bridge(client, host, pipefd[0]);
                fprintf(stderr, "network helper: engine %u left (status %d)\n", served, e);
            } else
                fprintf(stderr, "network helper: connection refused (status %d)\n", e);
            close(client);
            client = -1;
            if (e == ENETDOWN) { /* vmnet's interface went down: nothing to serve */
                error = e;
                break;
            }
        }
    done:
        if (client >= 0)
            close(client);
        if (listener >= 0)
            close(listener);
        if (host) {
            int e = pt_net_host_close(host);
            if (!error)
                error = e;
        }
        for (unsigned k = 0; k < 2; k++)
            if (pipefd[k] >= 0)
                close(pipefd[k]);
        if (path[0])
            unlink(path);
        rmdir(directory);
        if (error)
            fprintf(stderr, "network helper stopped: status %d\n", error);
        return error ? 1 : 0;
    }
}
