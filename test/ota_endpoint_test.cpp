#include "OtaEndpoint.h"
#include <cassert>
#include <iostream>
using ffheater::otaEndpointAllowed;
static sockaddr_storage v4(const char* ip) {
    sockaddr_in a{}; a.sin_family = AF_INET;
    assert(inet_pton(AF_INET, ip, &a.sin_addr) == 1);
    sockaddr_storage s{}; std::memcpy(&s, &a, sizeof(a)); return s;
}
static sockaddr_storage v6(const char* ip) {
    sockaddr_in6 a{}; a.sin6_family = AF_INET6;
    assert(inet_pton(AF_INET6, ip, &a.sin6_addr) == 1);
    sockaddr_storage s{}; std::memcpy(&s, &a, sizeof(a)); return s;
}
int main() {
    const auto local = v4("192.168.4.1"), peer = v4("192.168.4.2");
    const auto mappedLocal = v6("::ffff:192.168.4.1"), mappedPeer = v6("::ffff:192.168.4.2");
    const auto n4 = sizeof(sockaddr_in), n6 = sizeof(sockaddr_in6);
    assert(otaEndpointAllowed(local,n4,peer,n4));
    assert(otaEndpointAllowed(mappedLocal,n6,mappedPeer,n6));
    assert(otaEndpointAllowed(local,n4,mappedPeer,n6));
    assert(otaEndpointAllowed(mappedLocal,n6,peer,n4));
    assert(!otaEndpointAllowed(mappedLocal,n4,mappedPeer,n6));
    assert(!otaEndpointAllowed(v4("192.168.1.1"),n4,peer,n4));
    assert(!otaEndpointAllowed(local,n4,v4("192.168.1.2"),n4));
    assert(!otaEndpointAllowed(local,n4,v4("192.168.4.1"),n4));
    assert(!otaEndpointAllowed(local,n4,v4("192.168.4.255"),n4));
    assert(!otaEndpointAllowed(local,n4,v4("192.168.4.0"),n4));
    assert(!otaEndpointAllowed(mappedLocal,n6,v6("fe80::1"),n6));
    assert(!otaEndpointAllowed(mappedLocal,n6,v6("::192.168.4.2"),n6));
    std::cout << "PASS: 12 OTA endpoint checks\n";
}
