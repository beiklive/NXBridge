#include <switch.h>
#include "nxbridge.h"
#include "trip.hpp"
#include <atomic>
#include <sys/stat.h>
#include <deque>
#include "step.hpp"
#include "workspace.hpp"
#include "preview_jpeg.hpp"
#include "keep_awake.hpp"
#include "metrics.hpp"
#include "../sysmodule/gate.hpp"
extern "C" bool nxbOpenException(const char*) __attribute__((weak));
extern "C" void nxbCloseException() __attribute__((weak));
namespace {
using namespace nxb;
Trip trip;
Remote remote;
bool active=false;
Thread worker{};
Mutex logLock{};
std::atomic<bool> stopping{false};
std::atomic<bool> online{false};
std::atomic<u64> heartbeat{0};
std::atomic<uint32_t> activityCount{0},activityResult{0};
std::atomic<bool> activityActive{false};
KeepAwake awake;
bool restart=false;
Input observed{};
int inputs=0;
bool started=false, sockets=false, curl=false;
u64 began=0, sequence=0;
string logPath;
std::deque<string> recent;
std::atomic<uint32_t> frames{0};
u64 nowMs() { return armTicksToNs(armGetSystemTick())/1000000; }
string snapshot() {
    string lines;
    mutexLock(&logLock);
    for (const auto& event:recent) lines+=event;
    mutexUnlock(&logLock);
    string hex(lines.size()*2+1,'\0');
    sodium_bin2hex(hex.data(),hex.size(),reinterpret_cast<const unsigned char*>(lines.data()),lines.size());
    hex.pop_back();
    return hex;
}
bool responding() {
    return !stopping.load() && nowMs()-heartbeat.load()<1000;
}
string capture(const string& session, const Command& cmd) {
    alignas(4096) static u8 data[CAPSSC_JPEG_BUFFER_SIZE];
    u64 size=0;
    if (!responding() || R_FAILED(capsscInitialize())) return "capture_service";
    Result rc=capsscCaptureJpegScreenShot(&size,data,sizeof(data),ViLayerStack_Screenshot,500000000);
    capsscExit();
    if (!responding() || rc || size<5 || size>sizeof(data)) return "capture_failed";
    std::string_view jpeg(reinterpret_cast<char*>(data),size);
    if (cmd.preview) jpeg=previewJpeg(jpeg);
    if (jpeg.empty() || !responding()) return "preview_failed";
    string error;
    remote.transfer("frame",session,cmd.id,"ok",jpeg,32,error,
                    cmd.name=="step" ? hidReport(inputs,observed) : string{});
    return error.empty() ? "ok" : "upload_failed";
}
string controls(const string& session,Command& cmd) {
    if (cmd.name=="screenshot" || (cmd.name=="step" && !cmd.count)) return capture(session,cmd);
    if (cmd.name=="input") {cmd.sequence[0]=cmd.pad;cmd.count=1;}
    Controller pad;
    StepRunner runner;
    Input sample;
    runner.start(nowMs());
    while (responding()) {
        const auto event=runner.tick(pad,cmd,nowMs(),sample);
        if (event=="capture") return capture(session,cmd);
        if (event=="input") {
            ++inputs;
            observed=sample;
            if (cmd.name=="input") return "ok";
            if (runner.lastInput(cmd)) runner.afterDraw(nowMs());
        } else if (!event.empty()) return event;
        svcSleepThread(3000000);
    }
    runner.cancel(pad);
    return "stopped";
}
void communicate(void*) {
    const auto session=sessionId(randomGet64());
    string ack="-",result="ok";
    Metrics metrics;
    while (!stopping.load()) {
        auto report=string("{\"schema\":1,\"complete\":true,\"scope\":\"foreground_nro\",\"version\":\"" NXB_VERSION
            "\",\"checks\":[],\"workspace\":1,\"run\":\"")+trip.id()+"\",\"target\":\""+trip.hash()+
            "\",\"elapsed_ms\":"+std::to_string(nowMs()-began)+",\"frames\":"+std::to_string(frames.load())+
            ",\"lifecycle\":1,\"extended_pad\":1,\"pid\":"+std::to_string(trip.pid)+
            ",\"hid\":"+hidReport(inputs,observed)+",\"metrics\":"+metrics.read(true,frames.load())+
            ",\"responsive\":"+(responding() ? "true" : "false")+
            ",\"keep_awake\":{\"active\":"+(activityActive.load() ? "true" : "false")+
            ",\"reports\":"+std::to_string(activityCount.load())+
            ",\"result\":"+std::to_string(activityResult.load())+"}"+
            ",\"log_hex\":\""+snapshot()+"\"}";
        string error;
        auto cmd=remote.poll(session,ack,report,error,result);
        online.store(error.empty());
        if (stopping.load()) break;
        if (!cmd.id.empty()) {
            ack=cmd.id;
            result="unsupported";
            if (cmd.name=="work") {
                bool again=cmd.work=="restart "+trip.id()+"\n";
                bool end=cmd.work=="finish "+trip.id()+"\n";
                bool accepted=responding() && (again || end);
                remote.transfer("receipt",session,ack,"ok",accepted ? "+accepted":"!target_running",32,error);
                if (accepted && error.empty() && responding()) {
                    restart=again;
                    stopping.store(true);
                    break;
                }
            } else if (cmd.name=="input" || cmd.name=="step" || cmd.name=="screenshot")
                result=controls(session,cmd);
        }
        if (!error.empty()) svcSleepThread(300000000);
    }
}
constexpr auto home="sdmc:/switch/NXBridge/NXBridge.nro";
}

extern "C" bool nxbStart() {
    if (!envHasNextLoad() || !remote.read(ConfigFile) || !trip.load() ||
        trip.phase!='L' || !trip.matches(remote) || !trip.write('R')) return false;
    active=true;
    began=nowMs();
    heartbeat.store(began);
    string dir=string(Root)+"/work/results";
    mkdir(dir.c_str(),0755);
    logPath=dir+"/"+trip.id()+".log";
    nxbLog("NXBridge.Target.v1");
    nxbLog("target started");
    if (nxbOpenException) nxbLog(nxbOpenException(trip.id().c_str()) ? "crash record ready" : "crash record unavailable");
    remote.workspace=true;
    remote.nativeSteps=true;
    remote.waitForWork=true;
    sockets=R_SUCCEEDED(socketInitializeDefault());
    curl=sockets && curl_global_init(CURL_GLOBAL_DEFAULT)==CURLE_OK;
    if (curl && R_SUCCEEDED(threadCreate(&worker,communicate,nullptr,nullptr,256*1024,0x31,-2))) {
        started=R_SUCCEEDED(threadStart(&worker));
        if (!started) threadClose(&worker);
    }
    if (!started) nxbLog("telemetry unavailable");
    envSetNextLoad(home,home);
    return true;
}
extern "C" void nxbLog(const char* message) {
    if (!active || !message) return;
    size_t length=0;
    while (length<256 && message[length]) ++length;
    string text(message,length);
    for (char& c:text) if (static_cast<unsigned char>(c)<32) c=' ';
    mutexLock(&logLock);
    string event=std::to_string(++sequence)+" "+std::to_string(nowMs()-began)+" "+text+"\n";
    if (recent.size()>=12) recent.pop_front();
    recent.push_back(event);
    struct stat st{};
    if (!stat(logPath.c_str(),&st) && st.st_size>=2*1024*1024) {
        auto old=logPath+".previous";
        remove(old.c_str());
        rename(logPath.c_str(),old.c_str());
    }
    auto* f=fopen(logPath.c_str(),"ab");
    if (f) { fwrite(event.data(),1,event.size(),f); fclose(f); }
    mutexUnlock(&logLock);
}
extern "C" void nxbFailure(unsigned code,const char* message) {
    if (!active) return;
    trip.failure=code;
    trip.write('R');
    nxbLog(message);
}
extern "C" bool nxbFrame() {
    if (!active || appletGetFocusState()!=AppletFocusState_InFocus) return false;
    heartbeat.store(nowMs());
    awake.tick(nowMs(),online.load(),appletReportUserIsActive);
    activityCount.store(awake.reports);
    activityResult.store(awake.result);
    activityActive.store(awake.active());
    ++frames;
    return !stopping.load();
}
extern "C" void nxbFinish() {
    if (!active) return;
    stopping.store(true);
    if (started) { threadWaitForExit(&worker); threadClose(&worker); }
    remote.disconnect();
    if (curl) curl_global_cleanup();
    if (sockets) socketExit();
    if (nxbCloseException) nxbCloseException();
    if (restart && fileHash(trip.path())==trip.hash() && trip.write('L') &&
        R_SUCCEEDED(envSetNextLoad(trip.path().c_str(),trip.path().c_str()))) {
        nxbLog("restarting target");
        active=false;
        return;
    }
    nxbLog("target finished");
    active=false;
    trip.write('D');
    envSetNextLoad(home,home);
}
