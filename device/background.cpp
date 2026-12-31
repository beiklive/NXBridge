#include "background.hpp"
#include "autoconnect.hpp"
#include "report.hpp"
#include <sys/stat.h>
#include <cstring>
#include <cerrno>
#include <unistd.h>
#include <sodium.h>

extern "C" const unsigned char nxb_module[], nxb_module_end[];
namespace nxb {
namespace {
constexpr auto Directory = ModuleDir;
u64 launched = 0;
bool writeFile(const string& path, const void* bytes, size_t size) {
    FILE* f = fopen(path.c_str(),"wb");
    if (!f) return false;
    bool ok = fwrite(bytes,1,size,f)==size;
    return fclose(f)==0 && ok;
}
bool identical(const string& name) {
    auto* f = fopen(name.c_str(),"rb");
    if (!f) return false;
    unsigned char block[4096];
    const auto len = size_t(nxb_module_end-nxb_module);
    size_t i = 0;
    for (; i<len;) {
        size_t n = std::min(sizeof(block),len-i);
        if (fread(block,1,n,f)!=n || memcmp(nxb_module+i,block,n)) break;
        i+=n;
    }
    bool ok = i==len && fgetc(f)==EOF && !ferror(f);
    fclose(f);
    return ok;
}
bool priorModule(const string& name) {
    // Only migrate exact modules delivered through our signed OTA channel.
    FILE* f=fopen(name.c_str(),"rb");
    if (!f) return false;
    crypto_hash_sha256_state hash{};
    crypto_hash_sha256_init(&hash);
    unsigned char buf[4096];
    size_t n;
    while ((n=fread(buf,1,sizeof(buf),f))) crypto_hash_sha256_update(&hash,buf,n);
    bool ok=!ferror(f);
    fclose(f);
    crypto_hash_sha256_final(&hash,buf);
    char hex[65]{};
    sodium_bin2hex(hex,sizeof(hex),buf,32);
    return ok && (!strcmp(hex,"7d9a5b481afe8fe7e75f206b44034cbd68de7dd768c266b3203fc9fcc9a1144e") ||
                  !strcmp(hex,"0d10becc7526476bbca0734f072587d4d798ce3adf8373e68d68c14a3f7ea5dc") ||
                  !strcmp(hex,"a1980f7ac53025d15bbfbfbddc05fd5509767addc1d2c24f61fca5fc063f197a") ||
                  !strcmp(hex,"83bec4031102d1ef3d017f4931b799533c35cecda84b4b851fbdcc441bf33905") ||
                  !strcmp(hex,"c10affcfd7259df7bdd645d2b2c5aa4e8b52f6629f4da9dda9196eccb76c2f07") ||
                  !strcmp(hex,"eaa69c12b5eea2d4890a5b78312e697bff3d53ad9999ab21c21bdf70567399f4") ||
                  !strcmp(hex,"4fdece32fe845e9a87373090dd2607ca5a1db4120251dab0a814da0eaa8eb100") ||
                  !strcmp(hex,"4f22a2177304669a80cc0f59b6c1f6163de136efa463636a9061937c909fe7d4") ||
                  !strcmp(hex,"bcd6cc67a906609f0e1b4f7763ce3304b3a14def6776485c344da7ae3c13315a") ||
                  !strcmp(hex,"00eedbf31659f4c21603ccfe495ef7a38ab6104d2770f2c6ea562cb6df46e593") ||
                  !strcmp(hex,"9f7451e0b7b6108cb88bd2d4e0347444c7ee1cc7c8bfae3685ed609ef594b9fd") ||
                  !strcmp(hex,"e765a82aed5c832a2b8003907bd5c8f77b97342cafd1a0601258bf3d28e62878") ||
                  !strcmp(hex,"dcb1105ccd3ee0fc4b0242c1e6ec58dfc3d4e09c2ce1a4c1729ec31dfd837815") ||
                  !strcmp(hex,"d3f0fc70c33cd865422b09aac7f949ec85023f954d371f614c4a6c9efbb01024") ||
                  !strcmp(hex,"e439cb9eb8c6b67983dfacf6914c0f8e8c61e38fbb035b17eceb3b487018d0f2") ||
                  !strcmp(hex,"c78734d167279db96eb35e776c51793faecb363c0ece2ded971b22eb48044956") ||
                  !strcmp(hex,"8dfa43801a2fd61d1dd1e1528f1f7c9453826914596f26c073105e5a18bf5938") ||
                  !strcmp(hex,"c1107c727f7a10a7eac9175bdbd6c8161f1f0ab3996294e805c7f009ce7bff8a") ||
                  !strcmp(hex,"70e2a0e6e81329a255f48981e7602c3d09750f2622e3960e02511bd7b8a34685") ||
                  !strcmp(hex,"0d267df6629094c847daecabe165bc31b64e3aea33211929f96f7924dfd900ee"));
}
string installModule() {
    const string dir = Directory, live = dir+"/exefs.nsp", part = dir+"/exefs.nsp.part";
    struct stat st{};
    if (stat("sdmc:/atmosphere",&st) || !S_ISDIR(st.st_mode)) return "未找到 Atmosphere 目录";
    if (mkdir("sdmc:/atmosphere/contents",0755) && errno!=EEXIST) return "无法创建 contents";
    bool existing=mkdir(Directory,0755)!=0;
    // Earlier upgrades may have already created exefs.nsp.previous on this SD card.
    const auto backup=dir+"/exefs.nsp.before-" NXB_VERSION;
    if (existing) {
        BootRecord record{};
        if (errno!=EEXIST || readBootRecord(BootFlag,record)==FlagState::Conflict)
            return "模块目录冲突，未覆盖";
        if (identical(live)) return {};
        if (!priorModule(live) || !stat(backup.c_str(),&st) || !stat(part.c_str(),&st))
            return "模块目录冲突，未覆盖";
    }
    if (!writeFile(part,nxb_module,nxb_module_end-nxb_module) || !identical(part) ||
        (existing && rename(live.c_str(),backup.c_str()))) {
        remove(part.c_str());
        if (!existing) rmdir(Directory);
        return "模块写入或回读失败";
    }
    if (rename(part.c_str(),live.c_str())) {
        if (existing && rename(backup.c_str(),live.c_str())) return "请恢复 exefs.nsp.before-" NXB_VERSION;
        remove(part.c_str());
        if (!existing) rmdir(Directory);
        return "模块替换失败";
    }
    return {};
}
}
bool autoConnectEnabled() {
    BootRecord record{};
    return readBootRecord(BootFlag,record)==FlagState::Owned;
}
bool autoConnectPaired() {
    Remote remote;
    return remote.read(ConfigFile) && approvedBoot(BootFlag,remote);
}
string refreshAutoModule() {
    if (!autoConnectEnabled()) return "disabled";
    if (!autoConnectPaired()) return "unpaired";
    if (!hosversionIsAtmosphere() || hosversionBefore(7,0,0)) return "unsupported";
    if (identical(string(Directory)+"/exefs.nsp")) return "current";

    // Only Atmosphere's pm::ResultProcessNotFound proves the old module has exited.
    // moduleRunning() also returns false for service failures.
    if (R_FAILED(pmdmntInitialize())) return "pm_error";
    u64 pid{};
    const Result rc = pmdmntGetProcessId(&pid,ModuleId);
    pmdmntExit();
    if (R_SUCCEEDED(rc)) return pid ? "busy" : "pm_error";
    if (rc!=MAKERESULT(15,1)) return "pm_error";
    return installModule().empty() ? "updated" : "install_failed";
}
string setAutoConnect(bool enabled) {
    BootRecord record{};
    auto state = readBootRecord(BootFlag,record);
    if (state==FlagState::Conflict) return "启动标记冲突，未更改";
    if (!enabled) {
        if (state==FlagState::Owned && (remove(BootFlag) || readBootRecord(BootFlag,record)!=FlagState::Missing))
            return "无法关闭开机连接";
        return {};
    }
    if (!hosversionIsAtmosphere() || hosversionBefore(7,0,0)) return "需要 Atmosphere 和 HOS 7+";
    Remote remote;
    if (!remote.read(ConfigFile) || !pairingRecord(remote,record)) return "请检查配对文件和证书";
    if (state==FlagState::Owned) return approvedBoot(BootFlag,remote) ? "" : "配对已变更，请先关闭";
    if (moduleRunning() && !identical(string(Directory)+"/exefs.nsp")) return "请先停止旧模块";
    auto error=installModule();
    if (!error.empty()) return error;
    if (mkdir((string(Directory)+"/flags").c_str(),0755) && errno!=EEXIST) return "无法创建 flags";
    const string part=string(BootFlag)+".part";
    struct stat st{};
    if (!stat(part.c_str(),&st) || errno!=ENOENT) return "启动标记临时文件冲突";
    if (!writeFile(part,record.data(),record.size()) || !approvedBoot(part.c_str(),remote) ||
        rename(part.c_str(),BootFlag)) {
        remove(part.c_str());
        return "写入开机设置失败";
    }
    if (!approvedBoot(BootFlag,remote)) {
        remove(BootFlag);
        return "开机设置回读失败";
    }
    return {};
}
bool moduleRunning() {
    if (R_FAILED(pmdmntInitialize())) return false;
    u64 pid{};
    bool ok = R_SUCCEEDED(pmdmntGetProcessId(&pid,ModuleId)) && pid;
    pmdmntExit();
    return ok;
}
string stopLocalModule() {
    revokeModule();
    const string file=string(Directory)+"/exefs.nsp";
    if (!identical(file) && !priorModule(file)) return "未识别模块文件";
    if (!moduleRunning()) return "后台已停止";
    Result rc=pmshellInitialize();
    if (!rc) {
        rc=pmshellTerminateProgram(ModuleId);
        pmshellExit();
    }
    return rc ? "停止失败 "+hex32(rc) : "已请求停止，请稍后按 A";
}
static bool clearMarker(const char* path) {
    for (int i=0;i<4;++i) {
        if (!remove(path) || errno==ENOENT) return true;
        svcSleepThread(10000000);
    }
    return false;
}
void revokeModule() {
    clearMarker(Launch);
    clearMarker(Handoff);
    clearMarker(Permit);
    clearMarker(Park);
    clearMarker(BridgePid);
    launched = 0;
}
bool manageModule() {
    // Opening the management page suspends control without restarting a live module.
    const auto token = permit();
    if (!token || !moduleRunning() || !clearMarker(Handoff) ||
        !identical(string(Directory)+"/exefs.nsp")) return false;
    launched = token;
    return true;
}
bool handoffModule(u64 bridgePid) {
    if (!launched || permit()!=launched || !moduleRunning()) return false;
    if (bridgePid ? !writeMarker(BridgePid,bridgePid) : !clearMarker(BridgePid)) return false;
    return writeMarker(Handoff,launched) && clearMarker(Park);
}
string moduleFeedback() {
    FILE* f = fopen(Feedback,"rb");
    if (!f) return {};
    char buf[80]{};
    size_t n = fread(buf,1,sizeof(buf)-1,f);
    fclose(f);
    if (!n || strspn(buf,"abcdefghijklmnopqrstuvwxyz0123456789_ .:/-ABCDEF")!=n) return {};
    return buf;
}
string startModule(bool parked) {
    if (!hosversionIsAtmosphere() || hosversionBefore(7,0,0)) return "需要 Atmosphere 和 HOS 7+";
    if (moduleRunning()) return "已有模块运行，请稍后再试";
    if (!clearMarker(Handoff) || !clearMarker(Park) || !clearMarker(BridgePid)) return "无法重置交接状态";
    string err = installModule();
    if (!err.empty()) return err;
    if (remove(Feedback) && errno!=ENOENT) return "无法重置模块状态";
    launched = ticksMs();
    if ((parked && !writeMarker(Park,launched)) || !writeMarker(Permit,launched) || !writeMarker(Launch,launched)) {
        revokeModule();
        return "无法写入会话";
    }
    Result rc = pmshellInitialize();
    if (R_SUCCEEDED(rc)) {
        const NcmProgramLocation loc{ModuleId,NcmStorageId_None,{}};
        u64 pid{};
        rc = pmshellLaunchProgram(PmLaunchFlag_None,&loc,&pid);
        pmshellExit();
        if (!rc && pid) return {};
    }
    revokeModule();
    return "pm:shell  /  " + hex32(rc);
}

static bool awaitPark() {
    for (int i=0;i<100;++i) {
        if (moduleFeedback()=="parked" && moduleRunning()) return true;
        svcSleepThread(50000000);
    }
    return false;
}
bool parkModule() {
    if (!launched || permit()!=launched || !moduleRunning()) return false;
    if (!writeMarker(Park,launched) || !clearMarker(Handoff) || !clearMarker(BridgePid)) return false;
    return awaitPark();
}
string prepareModule() {
    if (launched && permit()==launched && moduleRunning())
        return parkModule() ? "" : "park_failed";
    auto err=startModule(true);
    if (!err.empty()) return err;
    if (awaitPark()) return {};
    err=moduleFeedback();
    revokeModule();
    return err.empty() ? "module_timeout" : err;
}
}
