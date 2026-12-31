#include "update.hpp"
#include "update_key.hpp"
#include "autoconnect.hpp"
#ifdef __SWITCH__
#include "trip.hpp"
#include "workspace.hpp"
#include <sys/stat.h>
#endif
#ifdef __SWITCH__
#include <switch.h>
#endif
#include <sodium.h>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <cerrno>

namespace nxb {
namespace {
bool initVerifier() {
#ifdef __SWITCH__
    // The portlib's default POSIX random source isn't present on Horizon.
    static randombytes_implementation rng = {
        [](){return "libnx";}, [](){return uint32_t(randomGet64());},
        nullptr, nullptr, randomGet, nullptr
    };
    if (randombytes_set_implementation(&rng) != 0) return false;
#endif
    return sodium_init() >= 0;
}
bool ready() {
    static const bool ok = initVerifier();
    return ok;
}
bool parseVersion(const string& s, std::array<int,3>& parts) {
    const char* p = s.data();
    auto end = p + s.size();
    for (int i=0;i<3;i++) {
        if (p == end || *p < '0' || *p > '9') return false;
        auto n = std::from_chars(p,end,parts[i]);
        if (n.ec != std::errc{} || n.ptr-p > 5 || (n.ptr-p > 1 && *p == '0')) return false;
        p = n.ptr;
        if (i < 2 && (p == end || *p++ != '.')) return false;
    }
    return p == end;
}
template<size_t N> bool decode(const string& s, unsigned char (&buf)[N]) {
    return s.size() == 2*N && sodium_hex2bin(buf,N,s.data(),s.size(),nullptr,nullptr,nullptr)==0;
}
string digest(const string& data) {
    unsigned char hash[crypto_hash_sha256_BYTES];
    char text[65];
    crypto_hash_sha256(hash,reinterpret_cast<const unsigned char*>(data.data()),data.size());
    return sodium_bin2hex(text,sizeof(text),hash,sizeof(hash));
}
bool readBack(const string& path, const Release& release) {
    FILE* f = fopen(path.c_str(),"rb");
    if (!f) return false;
    string data(release.size, '\0');
    bool ok = fread(data.data(),1,data.size(),f) == data.size() && fgetc(f)==EOF && !ferror(f);
    fclose(f);
    return ok && verifyImage(release,data);
}
}

bool newer(const string& candidate, const string& current) {
    std::array<int,3> a{}, b{};
    return parseVersion(candidate,a) && parseVersion(current,b) && a > b;
}

#ifdef __SWITCH__
// A target run is signed for this particular paired foreground session.
bool startTrip(const string& command,const string& session,const Remote& remote,Trip& trip) {
    if (!ready() || command.size()!=4+16+1+64+1+128+1 || command.compare(0,4,"run ") ||
        command[20]!=' ' || command[85]!=' ' || command.back()!='\n') return false;
    auto id=command.substr(4,16), sha=command.substr(21,64);
    if ((id+sha).find_first_not_of("0123456789abcdef")!=string::npos) return false;
    string msg="NXBridge.Dev.v1 "+session+" "+id+" "+sha;
    unsigned char key[32], sig[64];
    if (!decode(ReleaseKey,key) || !decode(command.substr(86,128),sig) ||
        crypto_sign_verify_detached(sig,reinterpret_cast<const unsigned char*>(msg.data()),msg.size(),key)) return false;
    memcpy(trip.run,id.data(),16);
    memcpy(trip.digest,sha.data(),64);
    const auto path=trip.path();
    struct stat st{};
    if (stat(path.c_str(),&st) || !S_ISREG(st.st_mode) || st.st_size<0x80 || st.st_size>(128<<20) ||
        fileHash(path)!=sha || !pairingRecord(remote,trip.pairing)) return false;
    auto* f=fopen(path.c_str(),"rb");
    if (!f) return false;
    unsigned char header[128];
    bool ok=fread(header,1,sizeof(header),f)==sizeof(header);
    fclose(f);
    uint32_t size=0;
    memcpy(&size,header+24,4);
    u64 pid{};
    if (!ok || memcmp(header+16,"NRO0",4) || size<128 || size>st.st_size ||
        R_FAILED(svcGetProcessId(&pid,CUR_PROCESS_HANDLE))) return false;
    trip.pid=pid;
    return trip.write('L');
}
#endif

bool verifyRelease(const string& manifest, Release& out) {
    out = {};
    if (!ready() || manifest.size()>320 || manifest.compare(0,9,"NXBridge ")) return false;
    auto last = manifest.rfind(' ');
    unsigned char pub[crypto_sign_PUBLICKEYBYTES], sig[crypto_sign_BYTES], hash[32];
    if (!decode(ReleaseKey,pub) || !decode(manifest.substr(last+1),sig) ||
        crypto_sign_verify_detached(sig,reinterpret_cast<const unsigned char*>(manifest.data()),last,pub))
        return false;
    auto a = manifest.find(' ',9);
    if (a >= last) return false;
    auto b = manifest.find(' ',a+1);
    if (b >= last) return false;
    Release r;
    r.version = manifest.substr(9,a-9);
    r.sha = manifest.substr(b+1,last-b-1);
    auto n = std::from_chars(manifest.data()+a+1,manifest.data()+b,r.size);
    std::array<int,3> version{};
    if (n.ec != std::errc{} || n.ptr != manifest.data()+b || r.size < 0x4000 ||
        r.size > (16u<<20) || !parseVersion(r.version,version) || !decode(r.sha,hash)) return false;
    out = r;
    return true;
}

bool verifyImage(const Release& release, const string& bytes) {
    if (!ready() || bytes.size()!=release.size || bytes.size()<0x4000 ||
        bytes.compare(16,4,"NRO0") || digest(bytes)!=release.sha) return false;
    uint32_t base;
    uint64_t off, len;
    std::memcpy(&base,bytes.data()+24,4);
    if (base > bytes.size()-56 || bytes.compare(base,4,"ASET")) return false;
    std::memcpy(&off,bytes.data()+base+24,8);
    std::memcpy(&len,bytes.data()+base+32,8);
    if (len!=0x4000 || off>bytes.size()-len || base>bytes.size()-len-off) return false;
    auto p = bytes.data()+base+off;
    return std::memcmp(p,"NXBridge Probe",15)==0 && release.version.size()<16 &&
           std::memcmp(p+0x3060,release.version.c_str(),release.version.size()+1)==0;
}

bool requestedRelease(const Command& request, const Release& release, const string& current) {
    return request.name=="upgrade" && release.version==request.version &&
           release.sha==request.sha && newer(release.version,current);
}

// HBL reloads the NRO inside the same process. Keep a single-use handoff across
// that reload even on loaders that omit extra arguments. No auth tokens on disk.
namespace {
struct HandoffRecord {
    uint64_t pid, created;
    BootRecord pairing;
    char request[16], manifest[320];
    uint64_t length;
};
string handoffPath(const string& dir) { return dir+"/upgrade-resume.bin"; }
bool loadHandoff(const string& directory, HandoffRecord& record) {
    auto* f=fopen(handoffPath(directory).c_str(),"rb");
    if (!f) return false;
    bool ok=fread(&record,1,sizeof(record),f)==sizeof(record) && fgetc(f)==EOF && !ferror(f);
    return fclose(f)==0 && ok;
}
bool validRequest(const string& id) {
    return id.size()==16 && id.find_first_not_of("0123456789abcdef")==string::npos;
}
}
void clearResume(const string& directory) { remove(handoffPath(directory).c_str()); }
bool prepareResume(const string& directory, const Remote& remote, const string& id,
                   const string& manifest, uint64_t pid, uint64_t now) {
    HandoffRecord data{}, check{};
    Release release;
    if (!pid || !validRequest(id) || manifest.size()>sizeof(data.manifest) ||
        !verifyRelease(manifest,release) || !pairingRecord(remote,data.pairing)) return false;
    data.pid=pid;
    data.created=now;
    data.length=manifest.size();
    memcpy(data.request,id.data(),id.size());
    memcpy(data.manifest,manifest.data(),manifest.size());
    auto* f=fopen(handoffPath(directory).c_str(),"wb");
    if (!f) return false;
    bool ok=fwrite(&data,1,sizeof(data),f)==sizeof(data);
    if (fclose(f)==0 && ok && loadHandoff(directory,check) && !memcmp(&data,&check,sizeof(data))) return true;
    clearResume(directory);
    return false;
}
string takeResume(const string& directory, const Remote& remote, const string& version,
                  uint64_t pid, uint64_t now) {
    HandoffRecord data{};
    const bool loaded=loadHandoff(directory,data);
    if (remove(handoffPath(directory).c_str()) || !loaded || !pid || data.pid!=pid ||
        now<data.created || now-data.created>90000 || data.length>sizeof(data.manifest)) return {};
    const string request(data.request,sizeof(data.request));
    BootRecord current{};
    Release release;
    if (!validRequest(request) || !pairingRecord(remote,current) || data.pairing!=current ||
        !verifyRelease(string(data.manifest,data.length),release) || release.version!=version ||
        !readBack(directory+"/NXBridge.nro",release)) return {};
    return request;
}

// Both local confirmation and a paired update use this fixed NXBridge target.
bool install(const string& directory, const Release& release, const string& bytes, string& error) {
    error.clear();
    if (!verifyImage(release,bytes)) {error="更新文件校验失败"; return false;}
    string live = directory + "/NXBridge.nro";
    string stage = live + ".part", backup = live + ".bak";
    FILE* f = fopen(stage.c_str(),"wb");
    if (!f) {error="无法创建临时文件"; return false;}
    bool written = fwrite(bytes.data(),1,bytes.size(),f) == bytes.size();
    if (fclose(f)!=0 || !written || !readBack(stage,release)) {
        remove(stage.c_str());
        error="SD 卡回读失败";
        return false;
    }
    FILE* current = fopen(live.c_str(),"rb");
    if (!current) { remove(stage.c_str()); error="请从标准目录启动"; return false; }
    fclose(current);
    if ((remove(backup.c_str()) && errno!=ENOENT) || rename(live.c_str(),backup.c_str())) {
        remove(stage.c_str());
        error="无法备份旧版";
        return false;
    }
    if (rename(stage.c_str(),live.c_str())) {
        error = rename(backup.c_str(),live.c_str()) ? "请恢复 .bak 备份" : "替换失败，已还原";
        remove(stage.c_str());
        return false;
    }
    return true;
}
}
