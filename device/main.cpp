#include <switch.h>
#include <curl/curl.h>
#include <atomic>
#include <cstdio>
#include "probe.hpp"
#include "relay.hpp"
#include "ui.hpp"
#include "update.hpp"
#include "controller.hpp"
#include "step.hpp"
#include "preview_jpeg.hpp"
#include "background.hpp"
#include "autoconnect.hpp"
#include "keep_awake.hpp"
#include "workspace.hpp"
#include "wolog.hpp"
#include "trip.hpp"
#include "metrics.hpp"
#include "lan.hpp"

namespace {
using namespace nxb;
Framebuffer fb{};
FT_Library ft{};
FT_Face latin{}, han{};
Connection connection;
bool fontsActive = false;

bool initDisplay() {
    PlFontData standard{}, Chinese{};
    if (R_FAILED(plInitialize(PlServiceType_User))) return false;
    fontsActive = true;
    if (R_FAILED(plGetSharedFontByType(&standard, PlSharedFontType_Standard)) ||
        R_FAILED(plGetSharedFontByType(&Chinese, PlSharedFontType_ChineseSimplified)) ||
        FT_Init_FreeType(&ft) ||
        FT_New_Memory_Face(ft, static_cast<FT_Byte*>(standard.address), standard.size, 0, &latin) ||
        FT_New_Memory_Face(ft, static_cast<FT_Byte*>(Chinese.address), Chinese.size, 0, &han)) return false;
    return R_SUCCEEDED(framebufferCreate(&fb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2)) &&
           R_SUCCEEDED(framebufferMakeLinear(&fb));
}
void closeDisplay() {
    if (fb.has_init) framebufferClose(&fb);
    if (han) FT_Done_Face(han);
    if (latin) FT_Done_Face(latin);
    if (ft) FT_Done_FreeType(ft);
    if (fontsActive) plExit();
}
void redraw(const Report& r) {
    u32 stride = 0;
    connection.power = r.power=="battery" ? "电池" : r.power=="external" ? "外接供电" :
        r.power=="low_power" ? "低功率" : r.power=="unsupported" ? "供电异常" : "";
    auto* pixels = static_cast<u32*>(framebufferBegin(&fb, &stride));
    draw(pixels, int(stride/4), latin, han, r, connection);
    framebufferEnd(&fb);
}

u64 milliseconds() { return armTicksToNs(armGetSystemTick()) / 1000000; }

enum class Task { Poll, Upload, Check, Download, Upgrade, Work };
struct Exchange {
    Remote remote;
    KeepAwake awake;
    Trip trip;
    bool starting=false;
    string routingError;
    string session = "0000000000000000", ack = "-", outcome = "ok", payload, error;
    Command request;
    StepRunner step;
    string observed;
    string manifest;
    // Report the last completed frame with the next poll. These timestamps all
    // use the device clock and don't add a round trip to the current step.
    u64 received{}, captureStart{}, captured{}, encodeStart{}, uploadStart{};
    string lastFrame;
    Release release;
    Task task{};
    Thread worker{};
    std::atomic<bool> done{false};
    bool running = false;

    static void work(void* arg) {
        auto& x = *static_cast<Exchange*>(arg);
        const auto& remote = x.remote;
        switch (x.task) {
        case Task::Work:
            x.starting=false;
            if (x.request.work.compare(0,4,"run ")==0) {
                x.starting=remote.signedUpdate && startTrip(x.request.work,x.session,remote,x.trip);
                x.payload=x.starting ? "+"+x.trip.id() : "!target_rejected";
            } else if (x.request.work=="background\n" || x.request.work=="takeover\n") {
                x.payload=x.routingError.empty() ? "+ready" : "!"+x.routingError;
            } else if (x.request.work=="route lan\n" || x.request.work=="route cloud\n") {
                x.payload=remote.caFile.empty() ? "!private_ca_required" : "+switching";
            } else if (isLogRequest(x.request.work)) x.payload=readWoLog(x.request.work);
            else x.payload=workspace(string(Root)+"/work",x.request.work);
            remote.transfer("receipt",x.session,x.request.id,"ok",x.payload,32,x.error);
            break;
        case Task::Check:
        case Task::Upgrade:
            x.manifest = remote.transfer("update", x.session, "-", "ok", {}, 320, x.error);
            if (x.error.empty() && !verifyRelease(x.manifest,x.release)) x.error = "更新签名无效";
            if (x.task==Task::Check || !x.error.empty()) break;
            if (!requestedRelease(x.request,x.release,NXB_VERSION)) {
                x.error="目标版本或摘要不匹配";
                break;
            }
            [[fallthrough]];
        case Task::Download:
            x.payload = remote.transfer("update/nro", x.session, "-", "ok", {}, x.release.size, x.error);
            if (x.error.empty() && !verifyImage(x.release,x.payload)) x.error = "更新文件校验失败";
            break;
        case Task::Upload: {
            std::string_view jpeg=x.payload;
            x.encodeStart=milliseconds();
            if (x.request.preview) jpeg=previewJpeg(jpeg);
            x.uploadStart=milliseconds();
            if (jpeg.empty()) x.error="preview_failed";
            else remote.transfer("frame",x.session,x.ack,"ok",jpeg,32,x.error,x.observed);
            if (x.error.empty()) {
                const auto sent=milliseconds();
                x.lastFrame="{\"id\":\""+x.request.id+"\",\"input_wait_ms\":"+std::to_string(x.captureStart-x.received)+
                    ",\"capture_ms\":"+std::to_string(x.captured-x.captureStart)+
                    ",\"dispatch_ms\":"+std::to_string(x.encodeStart-x.captured)+
                    ",\"preview_ms\":"+std::to_string(x.uploadStart-x.encodeStart)+
                    ",\"upload_ack_ms\":"+std::to_string(sent-x.uploadStart)+
                    ",\"bytes\":"+std::to_string(jpeg.size())+"}";
            }
            break;
        }
        case Task::Poll:
            x.request = remote.poll(x.session,x.ack,x.payload,x.error,x.outcome);
            x.received=milliseconds();
            break;
        }
        x.done.store(true);
    }

    bool start(Task kind, string body = {}) {
        if (running) return false;
        task = kind;
        payload = std::move(body);
        done.store(false);
        error.clear();
        if (R_FAILED(threadCreate(&worker, work, this, nullptr, 256*1024, 0x31, -2))) return false;
        if (R_FAILED(threadStart(&worker))) {
            threadClose(&worker);
            return false;
        }
        running = true;
        return true;
    }

    void join() {
        if (!running) return;
        threadWaitForExit(&worker);
        threadClose(&worker);
        running = false;
    }
};

void stopRemote(Exchange& x, Controller& controller) {
    x.step.cancel(controller);
    x.awake={};
    connection.awake=AwakeState::Off;
    if (x.running && (x.task == Task::Poll || x.task == Task::Upload || x.task==Task::Work)) x.join();
    if (!x.running && x.remote.lan) x.remote.disconnect();
    if (x.starting) { clearTrip(); x.starting=false; }
    connection.enabled = connection.online = false;
    connection.message = "远程已关闭";
}

void run(PadState& pad, const string& path) {
    Report r;
    Exchange x;
    Metrics metrics;
    x.remote.waitForWork = true;
    x.remote.nativeSteps = true;
    x.remote.workspace = true;
    Controller controller;
    auto& ui = connection;
    BootRecord displayedPairing{};
    auto refreshAutoConnect = [&]() {
        ui.autoConnect = autoConnectEnabled();
        ui.autoPaired = ui.autoConnect && autoConnectPaired();
    };
    auto changeAutoConnect = [&](bool enable) {
        if (enable) {
            Remote disk;
            BootRecord current{};
            if (!disk.read(ConfigFile) || !pairingRecord(disk,current) || current != displayedPairing) {
                ui.autoError = "配对已更改，请重开 NXBridge";
                return;
            }
        }
        ui.autoError = setAutoConnect(enable);
        refreshAutoConnect();
    };
    const auto incomingToken=permit();
    const bool incoming=incomingToken && permit(Handoff)==incomingToken;
    bool parked=false;
    if (manageModule()) {
        parked=incoming && parkModule();
        if (!parked) {
            ui.modulePage = ui.moduleStarted = ui.managing = true;
            ui.moduleStatus = "已暂停远程操作";
        }
    } else revokeModule();
    bool interrupted = false;
    appletSetFocusHandlingMode(AppletFocusHandlingMode_SuspendHomeSleepNotify);
    AppletHookCookie cookie{};
    appletHook(&cookie, [](AppletHookType type, void* user){
        if (type == AppletHookType_OnResume ||
            (type == AppletHookType_OnFocusState && appletGetFocusState() != AppletFocusState_InFocus))
            *static_cast<bool*>(user) = true;
    }, &interrupted);
    auto showEndpoint=[&](){
        ui.lan=x.remote.lan;
        ui.server=ui.lan ? "https://"+lanAddress() : x.remote.origin;
    };
    if (x.remote.read(string(Root) + "/remote.conf")) showEndpoint();
    const string target = string(Root) + "/NXBridge.nro";
    const bool standard = path == target || "sdmc:" + path == target;
    u64 pid=0;
    if (R_FAILED(svcGetProcessId(&pid,CUR_PROCESS_HANDLE))) pid=0;
    x.remote.signedUpdate = ui.remoteUpdatable = standard && envHasNextLoad() && pid;
    const string resumed=standard ? takeResume(Root,x.remote,NXB_VERSION,pid,milliseconds()) : "";
    Trip prior;
    bool returning=false;
    string previous;
    if (standard && prior.load()) {
        returning=prior.phase=='D' && prior.matches(x.remote);
        prior.saveSummary();
        previous=prior.json();
        clearTrip();
    }
    const string moduleRefresh=standard && !ui.managing ? refreshAutoModule() : "skipped";
    refreshAutoConnect();
    probe(r, redraw, false);
    u64 nextPower = milliseconds()+30000;
    bool curlReady = false, check = !ui.server.empty(), installed = false;
    if (!check) ui.update = "未配置更新服务器";
    u64 next = 0, nextCheck = 0, ignoreUntil = ui.managing ? milliseconds()+400 : 0, nextModule = 0;
    bool handed = false;
    auto onlineReady = [&](){
        if (curlReady) return true;
        curlReady = initNetwork() && curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
        return curlReady;
    };
    auto connect = [&]() {
        ui.enabled = true;
        ui.message = "正在连接，按 Y 可断开";
        x.ack = "-";
        x.outcome = "ok";
        x.session = sessionId(randomGet64());
        x.lastFrame.clear();
        next = 0;
    };
    auto changeRoute=[&](bool lan) {
        if (x.running) x.join();
        stopRemote(x,controller);
        if (parked) {
            revokeModule();
            parked=false;
            for (int i=0;i<60 && moduleRunning();++i) svcSleepThread(50000000);
        }
        if (!x.remote.setLan(lan)) { ui.message="切换失败，检查配对证书"; return; }
        showEndpoint();
        check=false;
        nextCheck=milliseconds()+300000;
        ui.candidate.clear();
        ui.update="按 L 检查更新";
        if (onlineReady()) connect();
    };
    if ((!resumed.empty() || returning || parked || ui.lan) && !ui.managing && !interrupted &&
        appletGetFocusState()==AppletFocusState_InFocus && onlineReady()) {
        connect();
        check=false;
        nextCheck=milliseconds()+300000;
        ui.update=parked ? "已接管前台  /  " NXB_VERSION :
            returning ? "测试程序已返回  /  " NXB_VERSION :
            resumed.empty() ? "按 L 检查更新" : "远程升级完成  /  " NXB_VERSION;
        redraw(r);
    }
    auto finishCheck = [&]() {
        ui.candidate.clear();
        if (!x.error.empty()) ui.update = "检查失败  /  " + x.error;
        else if (newer(x.release.version,NXB_VERSION)) {
            ui.candidate = x.release.version;
            ui.update = "发现 " + ui.candidate + "   按 L 查看";
        } else ui.update = "已是最新版  /  " NXB_VERSION;
    };
    auto maintainDisplay = [&](u64 now) {
        const auto last=ui.awake;
        const bool wanted=(ui.enabled && ui.online) || (ui.installing && !ui.remoteInstalling);
        x.awake.tick(now,wanted,appletReportUserIsActive);
        ui.awake=!wanted ? AwakeState::Off : x.awake.active() ? AwakeState::Active : AwakeState::Failed;
        bool changed=last!=ui.awake;
        if (now>=nextPower && !x.step.active() && !controller.active() && !ui.installing) {
            nextPower=now+30000;
            const auto battery=r.battery, power=r.power;
            readPower(r);
            changed=changed || battery!=r.battery || power!=r.power;
        }
        return changed;
    };
    auto acknowledge = [&](const string& result) {
        x.ack = x.request.id;
        x.outcome = result;
        next = 0;
        if (result=="ok" && x.request.name=="step") return;
        ui.message = result == "ok" ? "操作成功  /  " + x.request.name : "操作失败  /  " + result;
        redraw(r);
    };
    auto capture = [&](){
        string jpeg;
        x.captureStart=milliseconds();
        auto error=grabJpeg(jpeg);
        x.captured=milliseconds();
        if (!appletMainLoop()) return false;
        if (interrupted || appletGetFocusState()!=AppletFocusState_InFocus) {
            stopRemote(x,controller);
        } else if (!error.empty()) acknowledge("capture_failed");
        else {
            x.ack=x.request.id;
            x.observed=x.request.name=="step" ? ui.board.json() : "";
            if (!x.start(Task::Upload,std::move(jpeg))) acknowledge("upload_thread");
        }
        return true;
    };
    bool away=false;
    u64 takeoverUntil=0;
    while (appletMainLoop()) {
        const u64 now = milliseconds();
        padUpdate(&pad);
        u64 keys = padGetButtonsDown(&pad);
        const bool focused = appletGetFocusState() == AppletFocusState_InFocus;
        if (takeoverUntil) {
            // No foreground polling while the resident owns HID. On resume,
            // wait until its last poll has drained before creating a new session.
            away=away || interrupted || !focused;
            interrupted=false;
            if (!focused || (!away && now<takeoverUntil)) {
                svcSleepThread(16000000);
                continue;
            }
            takeoverUntil=0;
            away=false;
            parked=parkModule();
            if (parked) connect();
            else ui.message="后台已停止，按 Y 重新连接";
            redraw(r);
            keys=0;
        }
        if (interrupted || !focused) {
            if (ui.enabled) stopRemote(x,controller);
            ui.confirm = ui.confirmAutoConnect = false;
            if (focused) redraw(r);
            interrupted = false;
            if (!focused) { svcSleepThread(30000000); continue; }
            keys = 0;
        }

        if (maintainDisplay(now)) redraw(r);

        // While a synthetic controller is attached, never interpret it as local consent.
        if (x.step.active()) {
            // Never treat a virtual PLUS/MINUS as a local menu action.
            keys=0;
            if (padIsHandheld(&pad)) {
                HidNpadHandheldState local{};
                if (hidGetNpadStatesHandheld(HidNpadIdType_Handheld,&local,1))
                    keys=local.buttons & (HidNpadButton_Plus|HidNpadButton_Minus);
            }
            if (keys) {
                stopRemote(x,controller);
                ignoreUntil=0;
            } else {
                Input observed{};
                auto event=x.step.tick(controller,x.request,now,observed);
                if (event=="input") {
                    ui.board.apply(observed,true);
                    ui.message="操作成功  /  input";
                    // A batch returns only its final frame. Keep every HID observation,
                    // without blocking the gap on intermediate framebuffer swaps.
                    if (x.step.lastInput(x.request)) {
                        redraw(r);
                        x.step.afterDraw(milliseconds());
                    }
                    ignoreUntil=now+160;
                } else if (event=="capture") {
                    if (!capture()) break;
                } else if (!event.empty()) acknowledge(event);
            }
        } else if (controller.active()) {
            Input observed{};
            auto result = controller.tick(now,observed);
            if (!result.empty()) {
                if (result=="ok") ui.board.apply(observed,true);
                ignoreUntil = now+160;
                acknowledge(result);
            }
            keys = 0;
        }
        if (now < ignoreUntil || ui.installing) keys = 0;

        if (ui.modulePage) {
            if (ui.moduleStarted && now>=nextModule) {
                nextModule = now+500;
                auto note = moduleFeedback();
                bool running = moduleRunning();
                ui.moduleOnline = running && note=="online";
                ui.moduleStatus = ui.moduleOnline ? (ui.managing ? "已连接，远程操作已暂停" : "中继已连接，等待退出") :
                    !running ? "模块已退出  /  "+note : note.empty() ? "等待模块初始化" : "连接中  /  "+note;
                if (!running) ui.moduleStarted = ui.managing = false;
                redraw(r);
            }
            if (ui.confirmAutoConnect) {
                // Only a fresh Plus press after the prompt can enable startup.
                // NXBridge's virtual pad cannot send Plus or Minus.
                if (keys & (HidNpadButton_B | HidNpadButton_Plus)) {
                    ui.confirmAutoConnect = false;
                    if (!(keys & HidNpadButton_B)) changeAutoConnect(true);
                    redraw(r);
                }
            } else if (keys & HidNpadButton_B) {
                bool wasActive = ui.moduleStarted;
                revokeModule();
                ui.moduleStarted = ui.moduleOnline = ui.managing = false;
                if (wasActive) {
                    ui.moduleStatus = "正在停止后台调试";
                    redraw(r);
                    for (int i=0; i<60 && moduleRunning(); ++i) svcSleepThread(50000000);
                }
                ui.modulePage = wasActive && moduleRunning();
                if (ui.modulePage) ui.moduleStatus = "仍在运行，请按 X 停止";
                else if (wasActive) {
                    ui.message = "本次后台调试已结束";
                    probe(r,redraw,false);
                }
                redraw(r);
            } else if (keys & HidNpadButton_Y) {
                ui.autoError.clear();
                if (ui.autoConnect) changeAutoConnect(false);
                else if (ui.server.empty()) ui.autoError = "请先配置 remote.conf";
                else if (!pairingRecord(x.remote,displayedPairing)) ui.autoError = "请检查配对文件和证书";
                else ui.confirmAutoConnect = true;
                redraw(r);
            } else if (ui.moduleStarted && (ui.moduleOnline || ui.managing) && (keys & HidNpadButton_Plus)) {
                handed = handoffModule();
                if (handed) break;
                ui.moduleStatus = "交接失败，请按 B 返回";
                redraw(r);
            } else if (!ui.moduleStarted && (keys & HidNpadButton_X)) {
                ui.moduleStatus=stopLocalModule();
                redraw(r);
            } else if (!ui.moduleStarted && (keys & HidNpadButton_A)) {
                ui.moduleStatus = ui.server.empty() ? "请先配置 remote.conf" : startModule();
                ui.moduleStarted = ui.moduleStatus.empty();
                if (ui.moduleStarted) ui.moduleStatus = "正在启动后台模块";
                nextModule = 0;
                redraw(r);
            }
            svcSleepThread(16000000);
            continue;
        }
        if (keys & HidNpadButton_Plus) {
            if (ui.enabled && ui.online && !ui.confirm) {
                stopRemote(x,controller);
                if (prepareModule().empty()) handed=handoffModule();
            }
            break;
        }
        if (ui.confirm) {
            if (keys & (HidNpadButton_A | HidNpadButton_B)) {
                ui.confirm = false;
                if (keys & HidNpadButton_A) {
                    ui.installing = x.start(Task::Download);
                    if (!ui.installing) ui.update = "无法创建下载线程";
                }
                redraw(r);
            }
        } else if ((keys & HidNpadButton_ZR) && !ui.server.empty()) {
            changeRoute(!ui.lan);
            redraw(r);
        } else if (keys & HidNpadButton_Minus) {
            if (ui.enabled) stopRemote(x,controller);
            if (x.running) { x.join(); finishCheck(); }
            ui.modulePage = true;
            if (parked) {
                parked=false;
                if (remove(Park)==0 && moduleRunning()) {
                    ui.moduleStarted=ui.managing=true;
                    nextModule=0;
                }
            }
            ui.moduleStatus.clear();
            ui.autoError.clear();
            refreshAutoConnect();
            redraw(r);
            continue;
        } else if (keys & HidNpadButton_Y) {
            if (ui.enabled) {
                stopRemote(x,controller);
                if (parked) { revokeModule(); parked=false; }
            }
            else if (ui.server.empty()) ui.message = "请先配置 remote.conf";
            else if (!onlineReady()) ui.message = "网络初始化失败";
            else {
                // An automatic check can still be using the previous session buffer.
                if (x.running) { x.join(); finishCheck(); }
                connect();
            }
            redraw(r);
        } else if (keys & HidNpadButton_L) {
            if (ui.server.empty()) ui.update = "未配置更新服务器";
            else if (!ui.candidate.empty()) {
                if (!standard) ui.update = "请从标准目录启动后更新";
                else {
                    if (ui.enabled) stopRemote(x,controller);
                    x.join();
                    ui.confirm = true;
                }
            } else check = true;
            redraw(r);
        } else if (keys & HidNpadButton_R) {
            ui.board.visible = !ui.board.visible;
            redraw(r);
        } else if (ui.board.visible && (keys & 0xfff3ff)) {
            auto l = padGetStickPos(&pad,0), right = padGetStickPos(&pad,1);
            ui.board.apply({int(keys & 0xf3ff),l.x,l.y,right.x,right.y,0},false);
            redraw(r);
        } else if (keys & (HidNpadButton_A | HidNpadButton_X)) {
            probe(r,redraw,(keys & HidNpadButton_X)!=0);
        }

        if (x.running && x.done.load()) {
            x.join();
            if (x.task == Task::Download || x.task==Task::Upgrade) {
                const bool remote=x.task==Task::Upgrade;
                ui.installing = ui.remoteInstalling = false;
                if (remote && x.error.empty()) {
                    if (!ui.enabled || !focused || interrupted || !ui.remoteUpdatable)
                        x.error="已取消远程升级";
                    else if (!prepareResume(Root,x.remote,x.request.id,x.manifest,pid,milliseconds()))
                        x.error="无法保存回连信息";
                }
                if (x.error.empty() && newer(x.release.version,NXB_VERSION) && standard &&
                    install(Root,x.release,x.payload,x.error)) {
                    installed = true;
                    ui.update = "安装成功，正在重载";
                } else {
                    ui.update = x.error.empty() ? "版本或安装路径错误" : x.error;
                    ui.candidate.clear();
                    if (remote) {
                        clearResume(Root);
                        if (ui.enabled) acknowledge("update_failed");
                    }
                }
                string{}.swap(x.payload);
                redraw(r);
                if (installed) break;
            } else if (x.task==Task::Work) {
                if (x.payload=="+switching" && x.error.empty() && ui.enabled && focused && !interrupted &&
                        (x.request.work=="route lan\n" || x.request.work=="route cloud\n")) {
                    changeRoute(x.request.work=="route lan\n");
                    redraw(r);
                    continue;
                }
                if (x.payload=="+ready" && x.error.empty() && ui.enabled && focused && !interrupted &&
                    (x.request.work=="background\n" || x.request.work=="takeover\n")) {
                    const bool leave=x.request.work=="background\n";
                    if (handoffModule(leave ? 0 : pid)) {
                        parked=false;
                        if (leave) { handed=true; break; }
                        stopRemote(x,controller);
                        takeoverUntil=milliseconds()+12000;
                        ui.message="后台已接管，等待 HOME";
                        redraw(r);
                        continue;
                    }
                    ui.message="交接失败，已保留前台";
                    redraw(r);
                }
                if (x.starting) {
                    const auto path=x.trip.path();
                    if (ui.enabled && focused && !interrupted && x.error.empty() &&
                        R_SUCCEEDED(envSetNextLoad(path.c_str(),path.c_str()))) break;
                    x.starting=false;
                    clearTrip();
                }
                x.ack=x.request.id;
                x.outcome=x.error.empty() ? "ok" : "work_failed";
                next=0;
            } else if (x.task == Task::Check) {
                finishCheck();
                redraw(r);
            } else if (x.task == Task::Upload) {
                x.payload.clear();
                acknowledge(x.error.empty() ? "ok" : x.error=="preview_failed" ? x.error : "upload_failed");
            } else if (ui.enabled) {
                ui.online = x.error.empty();
                const bool displayChanged=maintainDisplay(milliseconds());
                next = now + (!ui.online ? (ui.lan ? 150 : 4500) : x.request.waited ? 0 : 750);
                const auto& cmd = x.request;
                if (!ui.online || cmd.id.empty()) {
                    if (ui.lan && !ui.online) showEndpoint();
                    string message = ui.online ? (ui.lan ? "局域网直连  /  HOME 与自动交接" : "支持远程 HOME 和后台自动交接")
                        : ui.lan && x.error=="curl 7" ? "等待局域网电脑连接" : x.error + "  /  即将重试";
                    if (displayChanged || ui.message != message) {ui.message = message; redraw(r);}
                } else if (cmd.name=="work") {
                    if (cmd.work=="background\n" || cmd.work=="takeover\n") {
                        x.routingError=ui.remoteUpdatable ? prepareModule() : "not_available";
                        parked=x.routingError.empty();
                    }
                    if (!x.start(Task::Work)) acknowledge("work_thread");
                } else if (cmd.name=="upgrade") {
                    if (!ui.remoteUpdatable || !focused || interrupted || !newer(cmd.version,NXB_VERSION)) {
                        acknowledge("update_unavailable");
                    } else if (x.start(Task::Upgrade)) {
                        check=false;
                        nextCheck=now+300000;
                        ui.installing=ui.remoteInstalling=true;
                        ui.candidate=cmd.version;
                        ui.update="正在验证远程更新";
                        redraw(r);
                    } else acknowledge("update_thread");
                } else if (cmd.name == "probe") {
                    ui.board.visible = false;
                    probe(r,redraw,false);
                    acknowledge("ok");
                } else if (cmd.name=="step" && cmd.count) {
                    x.step.start(milliseconds());
                    continue;
                } else if (cmd.name=="screenshot" || cmd.name=="step") {
                    if (displayChanged) redraw(r);
                    if (!capture()) break;
                } else if (cmd.name == "input") {
                    auto error = controller.begin(cmd.pad,milliseconds());
                    if (!error.empty()) acknowledge(error);
                }
            }
        }

        if (!x.running && !x.step.active() && !controller.active() && !ui.confirm && !ui.installing) {
            if (check || (nextCheck && now >= nextCheck && ui.candidate.empty())) {
                check = false;
                nextCheck = now+300000;
                ui.update = onlineReady() && x.start(Task::Check) ? "正在检查更新" : "网络暂不可用";
                redraw(r);
            } else if (ui.enabled && now >= next) {
                auto json = r.json();
                json.resize(json.rfind('}'));
                if (ui.remoteUpdatable) json+=",\"remote_update\":true";
                json+=",\"workspace\":1,\"wolog\":1,\"resume\":1,\"extended_pad\":1,\"pid\":"+std::to_string(pid);
                if (ui.remoteUpdatable) json+=",\"handoff\":1";
                json+=",\"metrics\":"+metrics.read();
                if (ui.remoteUpdatable) json+=",\"target_sdk\":1";
                if (!previous.empty()) json+=",\"last_target\":"+previous;
                if (!resumed.empty()) json+=",\"resumed_update\":\""+resumed+"\"";
                if (!x.lastFrame.empty()) json+=",\"last_frame\":"+x.lastFrame;
                json+=",\"keep_awake\":"+x.awake.json();
                json+=",\"module_refresh\":\""+moduleRefresh+"\"";
                json += ",\"board\":" + ui.board.json() + "}";
                if (!x.start(Task::Poll,std::move(json))) {
                    stopRemote(x,controller);
                    ui.message = "无法创建通信线程";
                    redraw(r);
                }
            }
        }
        svcSleepThread(x.step.active() ? 2000000 : ui.enabled ? 4000000 : 16000000);
    }
    if (!handed) revokeModule();
    x.step.cancel(controller);
    appletUnhook(&cookie);
    x.join();
    x.remote.disconnect();
    if (curlReady) curl_global_cleanup();
    exitNetwork();
    if (installed && envHasNextLoad()) envSetNextLoad(target.c_str(),target.c_str());
}
}

int main(int argc, char** argv) {
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    PadState pad{};
    padInitializeAny(&pad);
    if (!initDisplay()) {
        closeDisplay();
        consoleInit(nullptr);
        printf("NXBridge: shared fonts or framebuffer unavailable.\nPress + to exit.\n");
        while (appletMainLoop()) {
            padUpdate(&pad);
            if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
            consoleUpdate(nullptr);
        }
        consoleExit(nullptr);
        return 1;
    }
    run(pad,argc > 0 && argv[0] ? argv[0] : "");
    closeDisplay();
    return 0;
}
