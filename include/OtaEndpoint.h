#pragma once
#include <cstdint>
#include <cstring>
#ifdef ARDUINO
#include <lwip/sockets.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#endif

namespace ffheater {
// Normalize only IPv4 and IPv4-mapped IPv6, never native IPv6.
inline bool otaIpv4(const sockaddr_storage& address, socklen_t len, uint32_t& ip) {
    if (address.ss_family == AF_INET && len >= sizeof(sockaddr_in)) {
        sockaddr_in v4{};
        std::memcpy(&v4, &address, sizeof(v4));
        ip = ntohl(v4.sin_addr.s_addr);
        return true;
    }
#if !defined(ARDUINO) || LWIP_IPV6
    if (address.ss_family == AF_INET6 && len >= sizeof(sockaddr_in6)) {
        sockaddr_in6 v6{};
        std::memcpy(&v6, &address, sizeof(v6));
        const uint8_t* b = v6.sin6_addr.s6_addr;
        for (int i=0; i<10; ++i) if (b[i] != 0) return false;
        if (b[10] != 0xff || b[11] != 0xff) return false;
        ip = (uint32_t(b[12]) << 24) | (uint32_t(b[13]) << 16) |
             (uint32_t(b[14]) << 8) | uint32_t(b[15]);
        return true;
    }
#endif
    return false;
}
inline bool otaEndpointAllowed(const sockaddr_storage& local, socklen_t localLen,
                               const sockaddr_storage& peer, socklen_t peerLen) {
    uint32_t destination = 0, source = 0;
    return otaIpv4(local, localLen, destination) && otaIpv4(peer, peerLen, source) &&
        destination == 0xC0A80401UL && (source & 0xFFFFFF00UL) == 0xC0A80400UL &&
        (source & 0xFFUL) > 1 && (source & 0xFFUL) < 255;
}
} // namespace ffheater
