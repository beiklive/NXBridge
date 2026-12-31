#include <switch.h>
#include <curl/curl.h>
#include <atomic>
#include <cstdio>
#include "background.hpp"
#include "autoconnect.hpp"
#include "controller.hpp"
#include "step.hpp"
#include "preview_jpeg.hpp"
#include "gate.hpp"
#include "wolog.hpp"

namespace {
using namespace nxb;
Result startup;
bool mounted, fsReady, clockReady, smReady;
bool automatic;
std::atomic<SessionState> current{SessionState{}};
std::atomic<u64> heartbeat{0};
std::atomic<u64> progress{0};
std::atomic<u64> applicationPid{0}, bridgePid{0}, applicationTitle{0};
u64 startedAt;
Remote remote;

void feedback(const char* stage, Result code=0) {
    FILE* f = fopen(Feedback,"wb");
    if (!f) return;
    if (code) fprintf(f,"%s %08x",stage,unsigned(code));
    else fputs(stage,f);
    fclose(f);
}

bool valid(unsigned epoch) {
    const auto state = current.load();
    const auto last = heartbeat.load();
    return state.phase != Phase::Stopped && state.revision == epoch && ticksMs()-last<150;
}

// AppletType_None has no applet self-controller. Use the idle notification
// directly and release the service after each call, even on an IPC error.
Result notifyActivity() {
    Service idle{};
    Result rc=smGetService(&idle,"idle:sys");
    if (R_FAILED(rc)) return rc;
    rc=serviceDispatch(&idle,5); // IPolicyManagerSystem::ReportUserIsActive
    serviceClose(&idle);
    return rc;
}

string capture(const string& session,const Command& cmd,unsigned epoch,const string& observed={}) {
    alignas(4096) static u8 jpeg[CAPSSC_JPEG_BUFFER_SIZE];
    u64 size{};
    Result rc = capsscInitialize();
    if (R_FAILED(rc)) return "capture_service";
    if (!valid(epoch)) { capsscExit(); return "locked"; }
    rc = capsscCaptureJpegScreenShot(&size,jpeg,sizeof(jpeg),ViLayerStack_Screenshot,500000000);
    capsscExit();
    if (rc || size<5 || size>sizeof(jpeg) || jpeg[0]!=255 || jpeg[1]!=216 ||
        jpeg[size-2]!=255 || jpeg[size-1]!=217) return "capture_failed";
    if (!valid(epoch)) return "locked";
    string error;
    std::string_view body(reinterpret_cast<char*>(jpeg),size);
    if (cmd.preview) body=previewJpeg(body);
    if (body.empty()) return "preview_failed";
    if (!valid(epoch)) return "locked";
    remote.transfer("frame",session,cmd.id,"ok",body,32,error,observed);
    return error.empty() ? "ok" : "upload_failed";
}
string executeStep(const string& session,const Command& cmd,unsigned epoch,int& count,Input& observed) {
    Controller pad;
    StepRunner runner;
    runner.start(ticksMs());
    while (valid(epoch)) {
        auto event=runner.tick(pad,cmd,ticksMs(),observed);
        if (event=="capture") return capture(session,cmd,epoch,hidReport(count,observed));
        if (event=="input") ++count;
        else if (!event.empty()) return event;
        svcSleepThread(4000000);
    }
    runner.cancel(pad);
    return "locked";
}
string play(const Input& keys,unsigned epoch,Input& observed) {
    Controller pad;
    if (!valid(epoch)) return "stopped";
    string result = pad.begin(keys,ticksMs());
    if (!result.empty()) return result;
    while (valid(epoch)) {
        result = pad.tick(ticksMs(),observed);
        if (!result.empty()) return result;
        svcSleepThread(8000000);
    }
    pad.cancel();
    return "locked";
}
void communicate(void*) {
    string session,ack,outcome;
    unsigned prior = ~0u;
    Input observed{};
    int count = 0;
    string networkStatus;
    BackgroundActivity activity;
    remote.nativeSteps=true;
    remote.systemKeys=true;
    for (;;) {
        progress.store(ticksMs());
        auto state = current.load();
        if (state.phase == Phase::Stopped) break;
        if (state.phase == Phase::Parked) {
            if (networkStatus!="parked") {
                remote.disconnect();
                session.clear();
                networkStatus="parked";
                feedback("parked");
            }
            svcSleepThread(50000000);
            continue;
        }
        unsigned epoch = state.revision;
        if (!valid(epoch)) { svcSleepThread(20000000); continue; }
        if (epoch!=prior || session.empty()) {
            if (epoch!=prior) activity.begin(automatic);
            prior=epoch;
            session=sessionId(randomGet64());
            ack="-";
            outcome="ok";
            count=0;
            observed={};
        }
        bool enabled = state.armed();
        remote.waitForWork = enabled;
        const auto pid=applicationPid.load(), title=applicationTitle.load();
        char program[17]{};
        if (title) snprintf(program,sizeof(program),"%016llx",(unsigned long long)title);
        string doc=residentReport(session,state.phase,(ticksMs()-startedAt)/1000,count,observed,
                                  automatic,activity.awake,pid,program,pid && pid==bridgePid.load());
        string error;
        auto cmd = remote.poll(session,ack,doc,error,outcome);
        // Keep retrying through a network outage without rewriting the SD card each poll.
        const string status=error.empty() ? "online" : error;
        if (status!=networkStatus) {
            feedback(status.c_str());
            networkStatus=status;
        }
        if (!valid(epoch)) continue;
        activity.poll(ticksMs(),enabled,error.empty(),cmd.name,notifyActivity);
        if (!cmd.id.empty() && enabled) {
            ack = cmd.id;
            if (cmd.name=="work" && isLogRequest(cmd.work)) {
                auto reply=readWoLog(cmd.work);
                if (!valid(epoch)) continue;
                remote.transfer("receipt",session,ack,"ok",reply,32,error);
                outcome=error.empty()?"ok":"work_failed";
            } else if (cmd.name=="work" && (cmd.work=="home\n" || cmd.work=="capture\n")) {
                Controller pad;
                const auto key=cmd.work=="home\n" ? HiddbgNpadButton_Home : HiddbgNpadButton_Capture;
                outcome=pad.systemButton(key,[epoch]{return valid(epoch);},
                                         [](int ms){svcSleepThread(s64(ms)*1000000);});
                remote.transfer("receipt",session,ack,"ok",outcome=="sent"?"+sent":"!"+outcome,32,error);
                outcome=error.empty()?"ok":"work_failed";
            }
            else if (cmd.name=="step") outcome=executeStep(session,cmd,epoch,count,observed);
            else if (cmd.name=="screenshot") outcome=capture(session,cmd,epoch);
            else if (cmd.name=="input") {
                outcome=play(cmd.pad,epoch,observed);
                if (outcome=="ok") ++count;
            } else outcome="unsupported";
            continue;
        }
        // A new session after an outage invalidates queued work. Older relays
        // reply "idle" immediately, so retain their original polling interval.
        if (!error.empty()) session.clear();
        int waits = !error.empty() ? 100 : cmd.waited ? 0 : enabled ? 18 : 50;
        for (int i=0; i<waits && valid(epoch); ++i) svcSleepThread(20000000);
    }
    // Best effort only. Local stop is effective even if the relay is unreachable.
    if (!session.empty() && networkStatus=="online") {
        string error;
        remote.poll(session,"-",residentReport(session,Phase::Stopped,(ticksMs()-startedAt)/1000,0,{},automatic),error,"stopped");
    }
}

void monitor(u64 token) {
    Thread thread{};
    Gate gate;
    bool parked=permit(Park)==token;
    gate.sample(false,0,false,parked);
    current.store(gate.state);
    heartbeat=ticksMs();
    progress.store(ticksMs());
    Result rc=threadCreate(&thread,communicate,nullptr,nullptr,160*1024,0x34,3);
    if (rc) {feedback("thread",rc); return;}
    rc=threadStart(&thread);
    if (rc) { feedback("start",rc); threadClose(&thread); return; }
    bool handed=false;
    u64 next=0, pid=0, previous=ticksMs();
    for (;;) {
        auto now=ticksMs();
        if (now>previous+2000) {
            // A suspended monitor is not evidence of a stuck network thread.
            ++gate.state.revision;
            progress.store(now);
            next=0;
        }
        previous=now;
        if (now>progress.load()+18000) break;
        if (now>=next) {
            if (permit()!=token) break;
            parked = permit(Park)==token;
            handed = !parked && permit(Handoff)==token;
            bridgePid.store(handed ? permit(BridgePid) : 0);
            next=now+200;
        }
        HidNpadHandheldState state{};
        bool present=hidGetNpadStatesHandheld(HidNpadIdType_Handheld,&state,1) &&
            (state.attributes & HidNpadAttribute_IsConnected);
        if (present && (state.buttons & (HidNpadButton_Plus|HidNpadButton_Minus))==
                (HidNpadButton_Plus|HidNpadButton_Minus)) break;
        Result query=handed ? pmdmntGetApplicationProcessId(&pid) : 0;
        if (!handed || R_FAILED(query)) pid=0;
        if (pid!=applicationPid.load()) {
            u64 title{};
            if (pid && R_FAILED(pmdmntGetProgramId(&title,pid))) title=0;
            applicationTitle.store(title);
            applicationPid.store(pid);
        }
        // A successful empty query or ProcessNotFound permits desktop debugging.
        // Other pm errors are not evidence that the desktop is active.
        gate.sample(handed,pid,false,parked,!query || query==MAKERESULT(15,1));
        current.store(gate.state);
        heartbeat.store(now);
        svcSleepThread(16000000);
    }
    gate.sample(false,0,true);
    current.store(gate.state);
    // A stalled system-service call must not keep this temporary module alive.
    s32 index{};
    if (R_FAILED(svcWaitSynchronization(&index,&thread.handle,1,2000000000LL)))
        svcExitProcess();
    threadClose(&thread);
    feedback("stopped");
}
}
extern "C" {
void __libnx_init_time(void);
u32 __nx_applet_type=AppletType_None;
u32 __nx_fs_num_sessions=1;
void __libnx_initheap() {
    alignas(4096) static u8 heap[960*1024];
    extern void *fake_heap_start, *fake_heap_end;
    fake_heap_start=heap;
    fake_heap_end=heap+sizeof(heap);
}
void __appInit() {
    startup=smInitialize();
    if (startup) return;
    smReady=true;
    startup=fsInitialize();
    if (startup) return;
    fsReady=true;
    startup=fsdevMountSdmc();
    if (startup) return;
    mounted=true;
    startup=setsysInitialize();
    if (startup) return;
    SetSysFirmwareVersion fw{};
    startup=setsysGetFirmwareVersion(&fw);
    setsysExit();
    if (startup) return;
    hosversionSet(MAKEHOSVERSION(fw.major,fw.minor,fw.micro));
    startup=timeInitialize();
    if (startup) return;
    clockReady=true;
    __libnx_init_time();
}
void __appExit() {
    if (clockReady) timeExit();
    if (mounted) fsdevUnmountAll();
    if (fsReady) fsExit();
    if (smReady) smExit();
}
}

int main() {
    if (!mounted) return 1;
    if (startup) { feedback("init",startup); return 1; }
    startedAt=ticksMs();
    auto token=permit(Launch);
    if (token && remove(Launch)) return 1;
    automatic=!token || permit()!=token || startedAt-token>15000;
    feedback("starting");
    if (!remote.read(ConfigFile)) { feedback("config"); return 1; }
    if (automatic) {
        if (!approvedBoot(BootFlag,remote)) { feedback("check_pairing"); return 1; }
        // Never reuse the last boot's permit or any queued commands.
        token=randomGet64();
        if (!writeMarker(Handoff,token) || !writeMarker(Permit,token)) {
            feedback("boot_session");
            return 1;
        }
    }
    Result rc=hidInitialize();
    if (rc) { feedback("hid",rc); return 1; }
    rc=pmdmntInitialize();
    if (rc) { feedback("pm",rc); hidExit(); return 1; }
    SocketInitConfig cfg{0x8000,0x8000,0,0,0x2400,0x2400,2,2,BsdServiceType_User};
    // During boot the network service can still be starting. Wi-Fi itself
    // need not be connected yet, the network thread handles reconnection.
    do {
        rc=socketInitialize(&cfg);
        if (!rc || !automatic || ticksMs()-startedAt>=30000 || permit()!=token) break;
        svcSleepThread(500000000);
    } while (true);
    if (rc) feedback("socket",rc);
    else {
        if (curl_global_init(CURL_GLOBAL_DEFAULT)==CURLE_OK) {
            monitor(token);
            remote.disconnect();
            curl_global_cleanup();
        } else feedback("curl_init");
        socketExit();
    }
    pmdmntExit();
    hidExit();
    return 0;
}
