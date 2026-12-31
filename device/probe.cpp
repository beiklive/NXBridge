#include <switch.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include "probe.hpp"
#include "background.hpp"

namespace nxb {
void readPower(Report& r, bool recordCalls) {
    auto ok=[&](const char* name,Result result) {
        return recordCalls ? r.result(name,result) : R_SUCCEEDED(result);
    };
    r.battery="--";
    r.power="unknown";
    if (!ok("psmInitialize",psmInitialize())) return;
    u32 pct=0;
    if (ok("psmGetBatteryChargePercentage",psmGetBatteryChargePercentage(&pct)) && pct<=100)
        r.battery=std::to_string(pct)+"%";
    PsmChargerType type{};
    if (ok("psmGetChargerType",psmGetChargerType(&type))) {
        switch (type) {
            case PsmChargerType_Unconnected: r.power="battery"; break;
            case PsmChargerType_EnoughPower: r.power="external"; break;
            case PsmChargerType_LowPower: r.power="low_power"; break;
            case PsmChargerType_NotSupported: r.power="unsupported"; break;
            default: break;
        }
    }
    psmExit();
}

namespace {
using std::to_string;
const string Directory = string(Root) + "/reports/";
Result socketResult = 0;
bool sockets = false;

void set(Check& c, State state, const string& text) {
    c.state = state;
    c.detail = text;
}

bool writeBytes(const string& path, const void* data, size_t size) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, size, f) == size;
    return fclose(f) == 0 && ok;
}

bool ensureDirectory(const string& path) {
    return mkdir(path.c_str(), 0755) == 0 || errno == EEXIST;
}

void storage(Report& r, Check& c) {
    if (!ensureDirectory(Root) || !ensureDirectory(string(Root) + "/reports")) {
        set(c, State::Failed, "mkdir / errno " + to_string(errno));
        return;
    }
    const string path = Directory + r.run + ".tmp";
    bool ok = writeBytes(path, r.run.data(), r.run.size());
    char data[64]{};
    if (ok) {
        FILE* f = fopen(path.c_str(), "rb");
        ok = f && fread(data, 1, sizeof(data), f) == r.run.size() && data == r.run;
        if (f) fclose(f);
    }
    if (remove(path.c_str()) != 0) ok = false;
    set(c, ok ? State::Pass : State::Failed, ok ? "写入、回读、删除" : "文件测试失败");
}

void systemInfo(Report& r, Check& c) {
    u32 v = hosversionGet();
    r.firmware = to_string(HOSVER_MAJOR(v)) + "." + to_string(HOSVER_MINOR(v)) +
                 "." + to_string(HOSVER_MICRO(v));
    r.atmosphere = hosversionIsAtmosphere();
    r.applet = int(appletGetAppletType());
    r.mode = (r.applet == AppletType_Application || r.applet == AppletType_SystemApplication)
             ? "Application" : "Applet";
    if (r.result("setsysInitialize", setsysInitialize())) {
        SetSysProductModel model{};
        if (r.result("setsysGetProductModel", setsysGetProductModel(&model))) {
            const char* names[] = {"Switch","Switch V1","Copper","Switch V2","Switch Lite","Calcio","Switch OLED"};
            if (unsigned(model) < sizeof(names)/sizeof(*names)) r.model = names[model];
        }
        setsysExit();
    }
    readPower(r,true);
    u64 bytes{};
    Result rc = svcGetInfo(&bytes, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    r.result("process_memory_limit", rc, to_string(bytes));
    set(c, v ? State::Pass : State::Failed, "HOS " + r.firmware + (r.atmosphere ? "  /  AMS" : ""));
}

// Test only the local socket stack. No broadcast, external requests or IP in reports.
bool loopback() {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001);
    socklen_t n = sizeof(addr);
    char got = 0;
    timeval timeout{0, 300000};
    bool ok = setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
        bind(fd, reinterpret_cast<sockaddr*>(&addr), n) == 0 &&
        getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &n) == 0 &&
        sendto(fd, "N", 1, 0, reinterpret_cast<sockaddr*>(&addr), n) == 1 &&
        recv(fd, &got, 1, 0) == 1 && got == 'N';
    close(fd);
    return ok;
}

void network(Report& r, Check& c) {
    bool udp = initNetwork() && loopback();
    r.result("socketInitializeDefault", socketResult);
    r.evidence.push_back({"udp_loopback", "", udp ? State::Pass : State::Failed});
    u32 ip = 0;
    if (r.result("nifmInitialize", nifmInitialize(NifmServiceType_User))) {
        if (!r.result("nifmGetCurrentIpAddress", nifmGetCurrentIpAddress(&ip))) ip = 0;
        nifmExit();
    }
    set(c, ip && udp ? State::Pass : State::Failed,
        string(ip ? "已分配 IP" : "无 IP") + (udp ? "  /  UDP 回环正常" : "  /  回环失败"));
}

void loader(Report&, Check& c) {
    bool supported = envHasNextLoad();
    set(c, supported ? State::Open : State::Skip, supported ? "NextLoad 可用" : "未提供 NextLoad");
}

void process(Report& r, Check& c) {
    u64 pid = 0, title = 0;
    Result rc = svcGetProcessId(&pid, CUR_PROCESS_HANDLE);
    bool ok = r.result("svcGetProcessId", rc, to_string(pid));
    if (r.result("pminfoInitialize", pminfoInitialize())) {
        if (ok) r.result("pminfoGetProgramId", pminfoGetProgramId(&title, pid));
        pminfoExit();
    }
    Result shell = pmshellInitialize();
    if (r.result("pmshellInitialize", shell)) {
        u64 appPid = 0;
        shell = pmshellGetApplicationProcessIdForShell(&appPid);
        r.result("pmshellGetApplicationProcessIdForShell", shell, to_string(appPid));
        pmshellExit();
    }
    string detail="前台应用 PID 查询";
    if (r.atmosphere && R_SUCCEEDED(pmdmntInitialize())) {
        r.result("nxbridge_module",0,(moduleRunning() ? "running / " : "inactive / ")+moduleFeedback());
        // AtmosphereGetCurrentLimitInfo, System group. Read-only, no limit changes.
        const char* labels[]={"system_memory","system_threads","system_events","system_transfer","system_sessions"};
        for (unsigned i=0; i<5; ++i) {
            const struct {u32 group, resource;} request{0,i};
            struct {s64 current, limit;} out{};
            Result status=serviceDispatchInOut(pmdmntGetServiceSession(),65001,request,out);
            r.result(labels[i],status,to_string(out.current)+"/"+to_string(out.limit));
            if (!status && !i) detail="系统可用 "+to_string((out.limit-out.current)/1024)+" KiB";
        }
        pmdmntExit();
    }
    set(c, shell ? State::Failed : State::Pass, shell ? "pm:shell " + hex32(shell) : detail);
}

void power(Report& r, Check& c) {
    Result rc = spsmInitialize();
    if (r.result("spsmInitialize", rc)) spsmExit();
    set(c, rc ? State::Failed : State::Open, rc ? hex32(rc) : "SPSM 已打开");
}

void capture(Report& r, Check& c) {
    if (!hosversionAtLeast(9, 0, 0)) {
        set(c, State::Skip, "需要 HOS 9.0+");
        return;
    }
    string jpeg;
    svcSleepThread(100000000);
    auto error = grabJpeg(jpeg,&r);
    if (!error.empty()) {
        set(c, State::Failed, error);
        return;
    }
    string file = r.run + ".jpg";
    if (writeBytes(Directory + file, jpeg.data(), jpeg.size())) r.image = file;
    set(c, State::Pass, r.image.empty() ? "JPEG 未能保存" : "JPEG  /  " + to_string(jpeg.size()/1024) + " KB");
}

// Use an unused FullKey slot and a distinctive stick sample, never HOME or a button.
bool samplePad(HiddbgHdlsHandle handle, unsigned occupied, Report& r) {
    HiddbgHdlsState state{};
    state.battery_level = 4;
    state.analog_stick_l = {12345, -9876};
    for (int attempt = 0; attempt < 35; ++attempt) {
        Result rc = hiddbgSetHdlsState(handle, &state);
        if (rc || !attempt) r.result("hiddbgSetHdlsState", rc);
        if (rc) break;
        svcSleepThread(20000000);
        for (int i = 0; i < 8; ++i) {
            auto id = static_cast<HidNpadIdType>(i);
            if ((occupied & (1u << i)) || !(hidGetNpadStyleSet(id) & HidNpadStyleTag_NpadFullKey)) continue;
            HidNpadFullKeyState input{};
            if (hidGetNpadStatesFullKey(id, &input, 1) && input.analog_stick_l.x == 12345 &&
                input.analog_stick_l.y == -9876 && (input.attributes & HidNpadAttribute_IsConnected))
                return true;
        }
    }
    return false;
}

void padTest(Report& r, Check& c, bool active) {
    if (hosversionBefore(7, 0, 0)) {
        set(c, State::Skip, "需要 HOS 7.0+");
        return;
    }
    Result rc = hiddbgInitialize();
    if (!r.result("hiddbgInitialize", rc)) {
        set(c, State::Failed, hex32(rc));
        return;
    }
    set(c, State::Open, "按 X 验证摇杆回读");
    if (active) {
        alignas(4096) static u8 work[4096];
        HiddbgHdlsSessionId session{};
        unsigned occupied = 0;
        for (int i = 0; i < 8; ++i)
            if (hidGetNpadStyleSet(static_cast<HidNpadIdType>(i))) occupied |= 1u << i;
        rc = hiddbgAttachHdlsWorkBuffer(&session, work, sizeof(work));
        if (r.result("hiddbgAttachHdlsWorkBuffer", rc)) {
            HiddbgHdlsDeviceInfo info{};
            info.deviceType = HidDeviceType_FullKey3;
            info.npadInterfaceType = HidNpadInterfaceType_Bluetooth;
            info.singleColorBody = 0xff827224;
            HiddbgHdlsHandle handle{};
            rc = hiddbgAttachHdlsVirtualDevice(&handle, &info);
            if (r.result("hiddbgAttachHdlsVirtualDevice", rc)) {
                bool observed = samplePad(handle, occupied, r);
                HiddbgHdlsState idle{};
                bool reset = r.result("neutral", hiddbgSetHdlsState(handle, &idle));
                bool detached = r.result("hiddbgDetachHdlsVirtualDevice", hiddbgDetachHdlsVirtualDevice(handle));
                set(c, observed ? State::Pass : State::Failed, observed ? "摇杆回读正常" : "未读到摇杆信号");
                if (!reset || !detached) set(c, State::Failed, "手柄清理异常");
            }
            if (!r.result("hiddbgReleaseHdlsWorkBuffer", hiddbgReleaseHdlsWorkBuffer(session)))
                set(c, State::Failed, "工作区释放失败");
        }
        if (rc) set(c, State::Failed, hex32(rc));
    }
    hiddbgExit();
}
} // namespace

string grabJpeg(string& image, Report* report) {
    image.clear();
    alignas(4096) static u8 jpeg[CAPSSC_JPEG_BUFFER_SIZE];
    u64 size = 0;
    Result rc = capsscInitialize();
    if (report) report->result("capsscInitialize", rc);
    if (R_SUCCEEDED(rc)) {
        rc = capsscCaptureJpegScreenShot(&size, jpeg, sizeof(jpeg), ViLayerStack_Screenshot, 500000000);
        if (report) report->result("capsscCaptureJpegScreenShot", rc, to_string(size));
        capsscExit();
    }
    if (rc) return hex32(rc);
    if (size < 4 || size > sizeof(jpeg) || jpeg[0] != 0xff || jpeg[1] != 0xd8 ||
        jpeg[size-2] != 0xff || jpeg[size-1] != 0xd9) return "jpeg_invalid";
    image.assign(reinterpret_cast<const char*>(jpeg),size);
    return {};
}

bool initNetwork() {
    if (!sockets) {
        socketResult = socketInitializeDefault();
        sockets = R_SUCCEEDED(socketResult);
    }
    return sockets;
}

void exitNetwork() {
    if (sockets) socketExit();
    sockets = false;
}

void probe(Report& r, Refresh refresh, bool testPad) {
    r = Report{};
    char stamp[32]{};
    time_t now = time(nullptr);
    tm date{};
    gmtime_r(&now, &date);
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &date);
    r.run = string(stamp) + "-" + hex32(u32(randomGet64())).substr(2);
    const string base = Directory + r.run;
    auto save = [&](const string& suffix) {
        const auto json = r.json();
        return writeBytes(base + suffix, json.data(), json.size());
    };
    auto step = [&](const char* key, auto fn) {
        r.checkpoint = key;
        if (r.row("storage").state == State::Pass) save(".partial");
        refresh(r);
        fn(r, r.row(key));
    };
    step("storage", storage);
    step("system", systemInfo);
    step("network", network);
    step("loader", loader);
    step("process", process);
    step("power", power);
    step("pad", [testPad](Report& report, Check& c){ padTest(report, c, testPad); });
    step("capture", capture);
    r.checkpoint = "done";
    r.complete = true;
    if (save(".tmp") && rename((base + ".tmp").c_str(), (base + ".json").c_str()) == 0) {
        r.saved = true;
        remove((base + ".partial").c_str());
    } else {
        remove((base + ".tmp").c_str());
    }
    refresh(r);
}
}
