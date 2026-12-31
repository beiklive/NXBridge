#pragma once
#ifdef __SWITCH__
#include <switch.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <unistd.h>
#include <cerrno>
#include <sodium.h>
#include <cstdio>
#include <cstring>
#include "relay.hpp"

namespace nxb {
constexpr auto LanMarker="sdmc:/switch/NXBridge/lan.mode";
constexpr int LanPort=19445;

inline bool useLan() {
    auto* f=fopen(LanMarker,"rb");
    if (!f) return false;
    fclose(f);
    return true;
}

inline string lanAddress() {
    u32 ip{};
    char addr[16]{};
    if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User))) {
        if (R_SUCCEEDED(nifmGetCurrentIpAddress(&ip)) && ip)
            inet_ntop(AF_INET,&ip,addr,sizeof(addr));
        nifmExit();
    }
    return addr[0] ? string(addr)+":19445" : "LAN / 19445";
}

inline bool privatePeer(const sockaddr_in& peer) {
    const auto ip=ntohl(peer.sin_addr.s_addr);
    return (ip>>24)==10 || (ip>>20)==0xac1 || (ip>>16)==0xc0a8;
}

inline string lanToken(const string& secret) {
    const auto message="NXBridge.LAN.v1 "+secret;
    unsigned char digest[32]{};
    crypto_hash_sha256(digest,reinterpret_cast<const unsigned char*>(message.data()),message.size());
    char token[65];
    return sodium_bin2hex(token,sizeof(token),digest,sizeof(digest));
}

// TCP is initiated by the computer. TLS is still initiated and verified by
// the console, so the bearer is sent only to its paired LAN certificate.
struct LanEndpoint {
    int listener=-1, discovery=-1;
    void closeAll() {
        if (listener>=0) close(listener);
        if (discovery>=0) close(discovery);
        listener=discovery=-1;
    }
    static int openPort(int type) {
        int fd=socket(AF_INET,type,0);
        if (fd<0) return -1;
        int reuse=1;
        setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&reuse,sizeof(reuse));
        sockaddr_in address{};
        address.sin_family=AF_INET;
        address.sin_port=htons(LanPort);
        if (bind(fd,reinterpret_cast<sockaddr*>(&address),sizeof(address)) ||
            (type==SOCK_STREAM && listen(fd,2))) {
            close(fd);
            return -1;
        }
        return fd;
    }
    void answer(const string& token) {
        sockaddr_in peer{};
        socklen_t len=sizeof(peer);
        unsigned char msg[56]{};
        auto* addr=reinterpret_cast<sockaddr*>(&peer);
        const auto n=recvfrom(discovery,msg,sizeof(msg),0,addr,&len);
        if (n!=24 || !privatePeer(peer) || memcmp(msg,"NXBLAN01",8)) return;
        crypto_auth_hmacsha256(msg+24,msg,24,reinterpret_cast<const unsigned char*>(token.data()));
        sendto(discovery,msg,sizeof(msg),0,addr,len);
    }
    int acceptLocal(const string& token) {
        if (listener<0) listener=openPort(SOCK_STREAM);
        if (listener<0) return -1;
        if (discovery<0) discovery=openPort(SOCK_DGRAM);
        pollfd fds[]={{listener,POLLIN,0},{discovery,POLLIN,0}};
        if (poll(fds,discovery>=0?2:1,550)<=0) return -1;
        if (fds[1].revents & POLLIN) answer(token);
        if (!(fds[0].revents & POLLIN)) return -1;
        sockaddr_in peer{};
        socklen_t len=sizeof(peer);
        int fd=accept(listener,reinterpret_cast<sockaddr*>(&peer),&len);
        if (fd>=0 && !privatePeer(peer)) {close(fd); return -1;}
        return fd;
    }
};

inline curl_socket_t lanOpen(void* data,curlsocktype purpose,struct curl_sockaddr*) {
    if (purpose!=CURLSOCKTYPE_IPCXN) return CURL_SOCKET_BAD;
    const auto* remote=static_cast<const Remote*>(data);
    return remote->endpoint->acceptLocal(lanToken(remote->secret));
}
inline int lanConnected(void*,curl_socket_t,curlsocktype) {
    return CURL_SOCKOPT_ALREADY_CONNECTED;
}
}
#endif
