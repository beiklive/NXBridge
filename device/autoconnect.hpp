#pragma once
#include "relay.hpp"
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sodium.h>

namespace nxb {
constexpr auto ModuleDir = "sdmc:/atmosphere/contents/42000000004e5842";
constexpr auto BootFlag = "sdmc:/atmosphere/contents/42000000004e5842/flags/boot2.flag";
constexpr auto ConfigFile = "sdmc:/switch/NXBridge/remote.conf";

// Atmosphere tests for the presence of boot2.flag. Store ownership and the
// locally approved pairing inside it so a different pairing needs fresh consent.
using BootRecord = std::array<unsigned char, 8 + crypto_hash_sha256_BYTES>;
constexpr char BootMagic[] = "NXB-A01";
enum class FlagState { Missing, Owned, Conflict };

inline FlagState readBootRecord(const char* path, BootRecord& record) {
    FILE* f = fopen(path, "rb");
    if (!f) return errno == ENOENT ? FlagState::Missing : FlagState::Conflict;
    bool valid = fread(record.data(),1,record.size(),f)==record.size() &&
        fgetc(f)==EOF && !ferror(f) && !memcmp(record.data(),BootMagic,sizeof(BootMagic));
    fclose(f);
    return valid ? FlagState::Owned : FlagState::Conflict;
}

inline bool pairingRecord(const Remote& remote, BootRecord& record) {
    if (remote.origin.empty() || remote.secret.empty()) return false;
    memcpy(record.data(), BootMagic, sizeof(BootMagic));
    crypto_hash_sha256_state hash{};
    crypto_hash_sha256_init(&hash);
    for (const string* field : {&remote.origin, &remote.secret})
        crypto_hash_sha256_update(&hash, reinterpret_cast<const unsigned char*>(field->c_str()), field->size()+1);
    if (!remote.caFile.empty()) {
        FILE* f = fopen(remote.caFile.c_str(), "rb");
        if (!f) return false;
        unsigned char buf[1024];
        size_t total=0;
        while (total<=16384) {
            size_t n=fread(buf,1,sizeof(buf),f);
            if (!n) break;
            crypto_hash_sha256_update(&hash,buf,n);
            total+=n;
        }
        bool valid=!ferror(f) && total && total<=16384;
        fclose(f);
        if (!valid) return false;
    }
    crypto_hash_sha256_final(&hash,record.data()+sizeof(BootMagic));
    return true;
}

inline bool approvedBoot(const char* path, const Remote& remote) {
    BootRecord stored{}, expected{};
    return readBootRecord(path,stored)==FlagState::Owned &&
           pairingRecord(remote,expected) && stored==expected;
}
}
