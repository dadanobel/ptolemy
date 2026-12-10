/* SPDX-License-Identifier: GPL-2.0-or-later */
#import "../../src/antikythera/egress.m"
#include <assert.h>
static struct sockaddr_storage address(const char *s) {
    struct sockaddr_storage storage={0};
    struct sockaddr_in *a=(void *)&storage;
    if (inet_pton(AF_INET,s,&a->sin_addr)==1) { a->sin_family=AF_INET; return storage; }
    struct sockaddr_in6 *b=(void *)&storage;
    b->sin6_family=AF_INET6; assert(inet_pton(AF_INET6,s,&b->sin6_addr)==1); return storage;
}
int main(void) {
    const char *blocked[]={"0.1.2.3","127.0.0.1","10.2.3.4","172.16.0.1","192.168.200.1","100.127.0.1",
        "169.254.1.2","192.0.2.1","203.0.113.1","198.19.0.1","224.0.0.1","255.255.255.255","::1","::",
        "fc00::1","fe80::1234","ff02::1","::ffff:127.0.0.1","64:ff9b::1","2001:db8::1","2002:0001::1","3fff::1"};
    for (unsigned i=0;i<sizeof blocked/sizeof *blocked;i++) {
        struct sockaddr_storage v=address(blocked[i]); assert(!public_ip((void *)&v));
    }
    struct sockaddr_storage local=address("8.8.8.9"), mask=address("255.255.255.0"), addr=address("8.8.8.8");
    struct ifaddrs net={.ifa_addr=(void *)&local,.ifa_netmask=(void *)&mask};
    assert(public_ip((void *)&addr) && !remote_ip((void *)&addr,&net));
    addr=address("1.1.1.1"); assert(remote_ip((void *)&addr,&net));
    addr=address("2606:4700::1111"); assert(remote_ip((void *)&addr,&net));
    addr=address("3fff:1000::1"); assert(public_ip((void *)&addr));
    assert(dns_name("www.example.org") && !dns_name("printer") && !dns_name("printer.Local") && !dns_name("x..example"));
    assert(!pt_web_destination_name(NULL) && !pt_web_destination_name("localhost") && !pt_web_destination_name("printer.local"));
    assert(!pt_web_destination_name("127.1") && !pt_web_destination_name("0x7f000001") && !pt_web_destination_name("::1"));
    assert(pt_web_destination_name("media.example.org") && pt_web_destination_name("2606:4700::1111"));
    puts("PASS destination classification, directly attached subnets, hostnames (no network requests)");
}
