/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The WebKit store and URLSession share a private, authenticated TCP egress policy. */
#import <Foundation/Foundation.h>
#import "egress.h"
#include <arpa/inet.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

/* Whether an address is a public one: IPv4 without the private, loopback, link-local, shared, multicast, benchmark and
 * documentation ranges; IPv6 global unicast without transition, protocol and documentation prefixes. */
static bool public_ip(const struct sockaddr *sa) {
    if (sa->sa_family == AF_INET) {
        uint32_t v = ntohl(((const struct sockaddr_in *)sa)->sin_addr.s_addr);
        unsigned a = v >> 24, b = (v >> 16) & 255;
        return a && a != 10 && a != 127 && a < 224 && !(a == 100 && b >= 64 && b < 128) &&
            !(a == 169 && b == 254) && !(a == 172 && b >= 16 && b < 32) && !(a == 192 && b == 168) &&
            (v >> 8) != 0xc00000 && (v >> 8) != 0xc00002 && (v >> 8) != 0xc05863 &&
            !(a == 198 && (b == 18 || b == 19)) && (v >> 8) != 0xc63364 && (v >> 8) != 0xcb0071;
    }
    if (sa->sa_family != AF_INET6) return false;
    const struct sockaddr_in6 *v = (const void *)sa;
    const uint8_t *b = v->sin6_addr.s6_addr;
    /* Native global unicast only. Exclude transition, protocol and documentation prefixes. */
    return !v->sin6_scope_id && (b[0] & 0xe0) == 0x20 &&
        !(b[0] == 0x20 && b[1] == 2) &&
        !(b[0] == 0x20 && b[1] == 1 && (b[2] < 2 || (b[2] == 0x0d && b[3] == 0xb8))) &&
        !(b[0] == 0x3f && b[1] == 0xff && b[2] < 0x10);
}
static const uint8_t *ip_bytes(const struct sockaddr *a) {
    if (a->sa_family == AF_INET) return (const void *)&((const struct sockaddr_in *)a)->sin_addr;
    return ((const struct sockaddr_in6 *)a)->sin6_addr.s6_addr;
}
/* A public address that is not one of this Mac's own and not on one of its networks. */
static bool remote_ip(const struct sockaddr *sa, const struct ifaddrs *ifs) {
    if (!public_ip(sa)) return false;
    for (; ifs; ifs = ifs->ifa_next) {
        const struct sockaddr *own = ifs->ifa_addr, *mask = ifs->ifa_netmask;
        if (!own || own->sa_family != sa->sa_family) continue;
        const uint8_t *a = ip_bytes(sa), *b = ip_bytes(own);
        size_t n = sa->sa_family == AF_INET ? 4 : 16;
        if (!memcmp(a, b, n)) return false;
        if (!mask || mask->sa_family != sa->sa_family) continue;
        const uint8_t *m = ip_bytes(mask);
        unsigned diff = 0, valid = 0;
        for (size_t i = 0; i < n; i++) { diff |= (a[i] ^ b[i]) & m[i]; valid |= m[i]; }
        if (valid && !diff) return false;
    }
    return true;
}
/* Whether s is a plain DNS name with a dot - not a local, mDNS or search name (.local, .lan, .internal, ...). */
static bool dns_name(const char *s) {
    size_t len = strlen(s);
    if (!len || len > 253 || !strchr(s,'.') || s[len-1]=='.') return false;
    const char *endings[] = {".local", ".localhost", ".internal", ".lan", ".home.arpa"};
    for (unsigned i=0; i<sizeof endings/sizeof *endings; i++) {
        size_t suffix=strlen(endings[i]);
        if (len>=suffix && !strcasecmp(s+len-suffix,endings[i])) return false;
    }
    size_t label=0;
    for (size_t i=0; i<len; i++) {
        unsigned char c=s[i];
        if (c=='.') { if (!label || s[i-1]=='-') return false; label=0; continue; }
        if (!((c>='a'&&c<='z') || (c>='A'&&c<='Z') || (c>='0'&&c<='9') || (label && c=='-')) || ++label>63) return false;
    }
    return label && s[len-1]!='-';
}
/* Reject local literals and search/mDNS names before either Apple framework can resolve them. */
bool pt_web_destination_name(const char *host) {
    if (!host || !*host) return false;
    struct sockaddr_in v4 = {.sin_family=AF_INET};
    if (inet_aton(host, &v4.sin_addr)) return public_ip((const struct sockaddr *)&v4);
    struct sockaddr_in6 v6 = {.sin6_family=AF_INET6};
    if (inet_pton(AF_INET6, host, &v6.sin6_addr) == 1) return public_ip((const struct sockaddr *)&v6);
    return dns_name(host);
}
/* count bytes read or written whole, EINTR retried. */
static bool transfer(int fd, void *data, size_t count, bool write_it) {
    uint8_t *p=data;
    while (count) {
        ssize_t n=write_it ? write(fd,p,count) : read(fd,p,count);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) return false;
        p+=n; count-=(size_t)n;
    }
    return true;
}
/* 10 s send and receive timeouts, no SIGPIPE, closed on exec. */
static void socket_limits(int fd) {
    struct timeval t={.tv_sec=10};
    int yes=1;
    setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof yes);
    setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&t,sizeof t);
    setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&t,sizeof t);
    fcntl(fd,F_SETFD,FD_CLOEXEC);
}
/* A TCP connection to host on port 80 or 443 only, after every address it resolves to is checked to be remote
 * (remote_ip); the checked address itself is connected, with no second lookup. -1: refused. */
static int dial_checked(const char *host, unsigned port, bool numeric) {
    if (port!=80 && port!=443) return -1;
    char fqdn[256], service[6];
    if (!numeric) {
        if (!dns_name(host)) return -1;
        snprintf(fqdn,sizeof fqdn,"%s.",host);
        host=fqdn;
    }
    snprintf(service,sizeof service,"%u",port);
    struct addrinfo hints={.ai_flags=AI_NUMERICSERV | (numeric ? AI_NUMERICHOST : 0), .ai_socktype=SOCK_STREAM}, *res=NULL;
    struct ifaddrs *ifs=NULL;
    if (getaddrinfo(host,service,&hints,&res)) return -1;
    int peer=-1;
    if (getifaddrs(&ifs) || !ifs) goto done;
    for (const struct addrinfo *a=res; a; a=a->ai_next)
        if (!remote_ip(a->ai_addr,ifs)) goto done;
    for (const struct addrinfo *a=res; a; a=a->ai_next) {
        peer=socket(a->ai_family,SOCK_STREAM,0);
        if (peer<0) continue;
        socket_limits(peer);
        struct timeval timeout={.tv_sec=5};
        setsockopt(peer,IPPROTO_TCP,TCP_CONNECTIONTIMEOUT,&(int){5},sizeof(int));
        setsockopt(peer,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof timeout);
        /* Connect the checked address itself. No second name lookup. */
        if (!connect(peer,a->ai_addr,a->ai_addrlen)) break;
        close(peer); peer=-1;
    }
done:
    if (ifs) freeifaddrs(ifs);
    freeaddrinfo(res);
    return peer;
}
/* Copies bytes both ways between the two sockets, each direction shut down as its source ends; stops on an error or
 * after 30 s without traffic. */
static void bridge(int fd,int peer) {
    struct pollfd f[2]={{fd,POLLIN,0},{peer,POLLIN,0}};
    uint8_t buf[16384];
    while (f[0].events || f[1].events) {
        int ready=poll(f,2,30000);
        if (ready<0 && errno==EINTR) continue;
        if (ready<=0) break;
        for (int i=0;i<2;i++) if (f[i].events && f[i].revents) {
            ssize_t n=read(f[i].fd,buf,sizeof buf);
            if (n<0 && errno==EINTR) continue;
            if (n<0 || (n && !transfer(i ? fd : peer,buf,(size_t)n,true))) return;
            if (!n) { shutdown(i ? fd : peer,SHUT_WR); f[i].fd=-1; f[i].events=0; }
        }
    }
}
/* One SOCKS5 client of the private proxy: username/password authentication with this run's secret, CONNECT only, the
 * destination through dial_checked, then bridged. */
static void serve(int fd, const char *secret) {
    uint8_t h[4], buf[256], flags[2]={5,2};
    if (!transfer(fd,h,2,false) || h[0]!=5 || !h[1] || !transfer(fd,buf,h[1],false) ||
        !memchr(buf,2,h[1]) || !transfer(fd,flags,2,true)) return;
    if (!transfer(fd,h,2,false) || h[0]!=1 || h[1]!=2 || !transfer(fd,buf,2,false) || memcmp(buf,"pt",2) ||
        !transfer(fd,h,1,false) || h[0]!=32 || !transfer(fd,buf,32,false)) return;
    unsigned diff=0;
    for (int i=0;i<32;i++) diff |= buf[i] ^ (uint8_t)secret[i];
    uint8_t auth[2]={1,(uint8_t)(diff!=0)};
    if (!transfer(fd,auth,2,true) || diff || !transfer(fd,h,4,false) || h[0]!=5 || h[1]!=1 || h[2]) return;
    char host[256];
    bool numeric=h[3]!=3;
    if (!numeric) {
        uint8_t n;
        if (!transfer(fd,&n,1,false) || !n || !transfer(fd,host,n,false) || memchr(host,0,n)) return;
        host[n]=0;
    } else {
        if (h[3]!=1 && h[3]!=4) return;
        if (!transfer(fd,buf,h[3]==1 ? 4 : 16,false) ||
            !inet_ntop(h[3]==1 ? AF_INET : AF_INET6,buf,host,sizeof host)) return;
    }
    if (!transfer(fd,h,2,false)) return;
    int peer=dial_checked(host,(unsigned)h[0]*256+h[1],numeric);
    uint8_t result[10]={5,(uint8_t)(peer<0 ? 2 : 0),0,1};
    bool sent=transfer(fd,result,sizeof result,true);
    if (peer>=0) { if (sent) bridge(fd,peer); close(peer); }
}
/* The private egress proxy, made once: a SOCKS5 listener on a loopback port with a random password, which WebKit's and
 * URLSession's connections go through (no failover to a direct connection). */
nw_proxy_config_t pt_web_egress(void) {
    static nw_proxy_config_t config;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        struct sockaddr_in a={.sin_len=sizeof a,.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
        int listener=socket(AF_INET,SOCK_STREAM,0);
        if (listener<0) return;
        fcntl(listener,F_SETFD,FD_CLOEXEC);
        socklen_t size=sizeof a;
        if (bind(listener,(struct sockaddr *)&a,size) || listen(listener,16) || getsockname(listener,(struct sockaddr *)&a,&size)) {
            close(listener); return;
        }
        NSString *password=[NSUUID.UUID.UUIDString stringByReplacingOccurrencesOfString:@"-" withString:@""];
        char port[6];
        snprintf(port,sizeof port,"%u",ntohs(a.sin_port));
        config=nw_proxy_config_create_socksv5(nw_endpoint_create_host("127.0.0.1",port));
        if (!config) { close(listener); return; }
        nw_proxy_config_set_username_and_password(config,"pt",password.UTF8String);
        nw_proxy_config_set_failover_allowed(config,false);
        dispatch_queue_t q=dispatch_get_global_queue(QOS_CLASS_UTILITY,0);
        dispatch_semaphore_t slots=dispatch_semaphore_create(24);
        dispatch_async(q,^{
            for (;;) {
                int client=accept(listener,NULL,NULL);
                if (client<0) { if (errno==EINTR) continue; break; }
                if (dispatch_semaphore_wait(slots,DISPATCH_TIME_NOW)) { close(client); continue; }
                dispatch_async(q,^{ @autoreleasepool {
                    socket_limits(client);
                    serve(client,password.UTF8String);
                    close(client); dispatch_semaphore_signal(slots);
                }});
            }
            close(listener);
        });
    });
    return config;
}
