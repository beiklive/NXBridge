// Windows renderer harness. No Switch service calls or claimed hardware results.
#include <cstdio>
#include <charconv>
#include <cstring>
#include <cstdlib>
#include <png.h>
#include <jpeglib.h>
#include <cassert>
#include "update.hpp"
#include <curl/curl.h>
#include "ui.hpp"
#include "relay.hpp"
#include "preview_jpeg.hpp"
#include "autoconnect.hpp"
#include "../sysmodule/gate.hpp"

using namespace nxb;
static FT_Library ft;
static FT_Face latin, han;

static void capture(const char* file, const Report& r, const Connection& connection) {
    std::vector<uint32_t> frame(1280*720, 0);
    draw(frame.data(), 1280, latin, han, r, connection);
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    img.width = 1280;
    img.height = 720;
    img.format = PNG_FORMAT_RGBA;
    if (!png_image_write_to_file(&img, file, 0, frame.data(), 0, nullptr)) std::exit(1);
}

static void loadFonts() {
    if (FT_Init_FreeType(&ft) || FT_New_Face(ft,"C:/Windows/Fonts/segoeui.ttf",0,&latin) ||
        FT_New_Face(ft,"C:/Windows/Fonts/msyh.ttc",0,&han)) std::exit(1);
}

static string jpeg(const Report& report, const Connection& ui) {
    std::vector<uint32_t> frame(1280*720);
    draw(frame.data(),1280,latin,han,report,ui);
    jpeg_compress_struct c{};
    jpeg_error_mgr err{};
    c.err = jpeg_std_error(&err);
    jpeg_create_compress(&c);
    unsigned char* data = nullptr;
    unsigned long length = 0;
    jpeg_mem_dest(&c, &data, &length);
    c.image_width=1280;
    c.image_height=720;
    c.input_components=4;
    c.in_color_space=JCS_EXT_RGBA;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c,95,TRUE);
    jpeg_start_compress(&c,TRUE);
    while (c.next_scanline < c.image_height) {
        auto row = reinterpret_cast<JSAMPROW>(frame.data()+1280*c.next_scanline);
        jpeg_write_scanlines(&c,&row,1);
    }
    jpeg_finish_compress(&c);
    string bytes(reinterpret_cast<const char*>(data),length);
    jpeg_destroy_compress(&c);
    free(data);
    return bytes;
}

static int fetch(Remote& remote, const string& directory) {
    string error, session = sessionId(1);
    auto manifest = remote.transfer("update",session,"-","ok",{},320,error);
    Release release, bad;
    if (!verifyRelease(manifest,release)) {
        printf("bad release: %s\n",error.c_str());
        return 6;
    }
    assert(!verifyRelease(manifest+"x",bad));
    auto altered = manifest;
    altered[9] = '9';
    assert(!verifyRelease(altered,bad));
    assert(newer("0.0.12","0.0.11") && newer("0.0.11","0.0.10") && newer("0.0.10","0.0.9") &&
           !newer("0.0.4","0.0.5") && !newer("0.0.5","0.0.5"));
    auto bytes = remote.transfer("update/nro",session,"-","ok",{},release.size,error);
    if (!verifyImage(release,bytes)) {
        printf("bad image: %s\n",error.c_str());
        return 7;
    }
    bytes.back() ^= 1;
    assert(!verifyImage(release,bytes));
    bytes.back() ^= 1;
    if (!directory.empty()) {
        Command update;
        assert(parseCommand("upgrade "+session+" "+release.version+" "+release.sha,update));
        assert(requestedRelease(update,release,"0.0.0"));
        assert(!requestedRelease(update,release,release.version));
        update.sha[0]^=1;
        assert(!requestedRelease(update,release,"0.0.0"));
        auto stage=[&](){ assert(prepareResume(directory,remote,session,manifest,42,250)); };
        auto resume=[&](){ return takeResume(directory,remote,release.version,42,255); };
        assert(!prepareResume(directory,remote,session,altered,42,250));
        stage();
        assert(resume().empty()); // prior NRO still on disk
        if (!install(directory,release,bytes,error)) return 8;
        stage();
        assert(takeResume(directory,remote,release.version,43,255).empty());
        stage();
        assert(takeResume(directory,remote,release.version,42,100000).empty());
        stage();
        assert(takeResume(directory,remote,"0.0.0",42,255).empty());
        stage();
        remote.secret[0]^=1;
        assert(resume().empty());
        remote.secret[0]^=1;
        stage();
        assert(resume()==session);
        assert(resume().empty());
    }
    printf("%s %s\n",release.version.c_str(),release.sha.c_str());
    return 0;
}

int main(int argc, char** argv) {
    if (argc==2 && string(argv[1])=="--awake") {
        KeepAwake awake;
        int calls=0;
        auto pulse=[&](){ return ++calls==2 ? 17u : 0u; };
        awake.tick(0,false,pulse);
        assert(!awake.active() && !calls);
        awake.tick(0,true,pulse);
        awake.tick(19999,true,pulse);
        assert(awake.active() && calls==1 && awake.reports==1);
        awake.tick(20000,true,pulse);
        awake.tick(24999,true,pulse);
        assert(!awake.active() && calls==2 && awake.result==17);
        puts(awake.json().c_str());
        awake.tick(25000,true,pulse);
        assert(awake.active() && awake.reports==2);
        awake.tick(25001,false,pulse);
        assert(!awake.active() && !awake.reports && !awake.next && calls==3);
        awake.tick(26000,true,pulse);
        awake.tick(99000,true,pulse);
        assert(calls==5); // A delayed tick doesn't replay missed reports.

        BackgroundActivity activity;
        activity.begin(true);
        activity.poll(0,false,true,"input",pulse);
        activity.poll(1,true,false,"step",pulse);
        activity.poll(2,true,true,"",pulse);
        assert(calls==5);
        activity.poll(3,true,true,"screenshot",pulse);
        activity.poll(20003,true,true,"",pulse);
        assert(calls==7 && activity.awake.reports==2);
        puts(residentReport(sessionId(42),Phase::Armed,20,0,{},true,activity.awake).c_str());
        activity.poll(20100,true,false,"",pulse);
        assert(!activity.awake.active());
        activity.begin(true); // switched application
        activity.poll(21000,true,true,"",pulse);
        assert(calls==7 && !activity.awake.active());
        activity.begin(false);
        activity.poll(22000,false,true,"",pulse);
        assert(calls==7);
        activity.poll(23000,true,true,"",pulse);
        assert(calls==8 && activity.awake.active());
        activity.poll(24000,false,true,"",pulse);
        assert(!activity.awake.active());
        puts(activity.awake.json().c_str());
        return 0;
    }
    Command parsedStep;
    const string update="upgrade 0000000000000001 ", sha(64,'a');
    assert(parseCommand(update+"0.0.13 "+sha,parsedStep) && parsedStep.sha==sha);
    for (auto bad : {"0.0","01.0.13","0.0.13.","0.0.1a","0.0.13 ","0.0.-1","0.0..13","1.0.123456"})
        assert(!parseCommand(update+bad+" "+sha,parsedStep));
    assert(!parseCommand(update+"0.0.13 "+sha+"a",parsedStep));
    assert(!parseCommand(update+"0.0.13 "+sha.substr(1),parsedStep));
    assert(!parseCommand(update+"0.0.13 "+string(64,'Z'),parsedStep));
    const string prefix="step 0000000000000001 ";
    const string press=" 16384 0 0 0 0 60";
    assert(parseCommand(prefix+"1 0 0 0",parsedStep) && parsedStep.preview && !parsedStep.count);
    assert(parseCommand(prefix+"0 40 50 2"+press+press,parsedStep));
    assert(parsedStep.count==2 && parsedStep.gap==50 && parsedStep.sequence[1].ms==60);
    for (auto bad : {"1 1 0 0","2 0 0 0","1 0 0 0 ","0 0 40 9","0 0 0 2",
                     "1 100 0 1 65536 0 0 0 0 100","0 0 0 1 1 32768 0 0 0 100"})
        assert(!parseCommand(prefix+bad,parsedStep));
    assert(!parseCommand(prefix+"1 0 39 2"+press+press,parsedStep));
    assert(parseCommand(prefix+"0 90 0 1 1024 0 0 0 0 90",parsedStep));
    assert(parseCommand(prefix+"0 90 0 1 2048 0 0 0 0 90",parsedStep));
    assert(!parseCommand(prefix+"1 1500 500 2 1 0 0 0 0 1500 1 0 0 0 0 1500",parsedStep));
    Gate gate;
    gate.sample(false,9,false);
    assert(gate.state.phase==Phase::Handoff);
    gate.sample(true,0,false);
    assert(gate.state.armed());
    gate.sample(true,0,false,true);
    assert(!gate.state.armed() && gate.state.phase==Phase::Parked);
    gate.sample(true,0,false,false,false);
    assert(gate.state.phase==Phase::Waiting);
    gate.sample(true,9,false);
    assert(gate.state.armed());
    const auto first=gate.state.revision;
    gate.sample(true,10,false);
    assert(gate.state.armed() && gate.state.revision!=first);
    gate.sample(false,10,false);
    assert(gate.state.phase==Phase::Handoff);
    gate.sample(true,10,false);
    assert(gate.state.armed());
    gate.sample(true,10,true);
    gate.sample(true,11,false);
    assert(gate.state.phase==Phase::Stopped);
    if (argc==4 && string(argv[1])=="--boot-test") {
        // The Python harness supplies an isolated directory and temporary pairing.
        Remote remote;
        assert(remote.read(argv[2]));
        const char* file=argv[3];
        BootRecord record{};
        assert(readBootRecord(file,record)==FlagState::Missing);
        assert(!approvedBoot(file,remote));
        assert(pairingRecord(remote,record));
        auto write=[&](size_t length) {
            FILE* f=fopen(file,"wb");
            assert(f && fwrite(record.data(),1,length,f)==length && fclose(f)==0);
        };
        write(record.size()-1);
        assert(readBootRecord(file,record)==FlagState::Conflict);
        write(record.size());
        assert(approvedBoot(file,remote));
        remote.origin+="1";
        assert(!approvedBoot(file,remote));
        remote.origin.pop_back();
        remote.secret[0]^=1;
        assert(!approvedBoot(file,remote));
        remote.secret[0]^=1;
        remote.caFile.clear();
        assert(!approvedBoot(file,remote));
        puts(residentReport(sessionId(23),Phase::Waiting,0,0,{},true).c_str());
        return 0;
    }
    if (argc==2 && string(argv[1])=="--resident") {
        Gate longSession;
        longSession.sample(true,9,false);
        const auto revision=longSession.state.revision;
        for (uint64_t t=16; t<=86400000; t+=16) {
            longSession.sample(true,9,false);
            assert(longSession.state.armed() && longSession.state.revision==revision);
        }
        puts(residentReport(sessionId(22),longSession.state.phase,86400,1,{16384,0,0,0,0,120}).c_str());
        return 0;
    }
    Report r;
    r.run = "20261227-100120-65a49b30";
    r.model = "Windows 测试";
    r.firmware = "20.0.0";
    r.mode = "Application";
    r.battery = "82%";
    r.applet = 0;
    r.atmosphere = true;
    r.result("escape", 42, "\"\\\n");
    r.checkpoint = "capture";
    const char* labels[] = {"HOS 20.0.0  /  AMS","已分配 IP  /  UDP 回环正常","写入、回读、删除",
        "NextLoad 可用","JPEG  /  124 KB","按 X 验证摇杆回读","前台应用 PID 查询","SPSM 已打开"};
    for (unsigned i=0; i<8; ++i) {
        if (i==4) continue;
        r.rows[i].state = (i==3 || i==5 || i==7) ? State::Open : State::Pass;
        r.rows[i].detail = labels[i];
    }
    if (argc == 1) {
        loadFonts();
        capture("docs/screens/scan.png", r, {});
    }
    r.checkpoint = "done";
    r.complete = r.saved = true;
    r.rows[4].state = State::Pass;
    r.rows[4].detail = labels[4];
    if (argc == 2 && string(argv[1]) == "--json") {
        std::printf("%s", r.json().c_str());
        return 0;
    }
    if (argc >= 3 && string(argv[1]) == "--fetch") {
        Remote remote;
        if (!remote.read(argv[2]) || curl_global_init(CURL_GLOBAL_DEFAULT)) return 3;
        int result = fetch(remote,argc==4 ? argv[3] : "");
        remote.disconnect();
        curl_global_cleanup();
        return result;
    }
    if (argc == 4 || argc == 5) {
        uint64_t seed = 0;
        auto end = argv[2] + std::strlen(argv[2]);
        auto parsed = std::from_chars(argv[2], end, seed, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != end) return 2;
        Remote remote;
        if (!remote.read(argv[1])) return 2;
        if (curl_global_init(CURL_GLOBAL_DEFAULT)) return 3;
        if (string(argv[3]) != "-") r.run = "20261227-100125-6c758692";
        string error;
        if (argc == 5 && (string(argv[4])=="--step" || string(argv[4])=="--native")) {
            auto id = sessionId(seed);
            remote.waitForWork = true;
            remote.nativeSteps = string(argv[4])=="--native";
            auto report=residentReport(id,Phase::Armed,30,0,{},true);
            auto cmd=remote.poll(id,"-",report,error);
            if (cmd.name=="input") {
                auto ack=residentReport(id,Phase::Armed,31,1,cmd.pad,true);
                cmd=remote.poll(id,cmd.id,ack,error);
            }
            if (cmd.name=="screenshot" || cmd.name=="step") {
                loadFonts();
                auto body=jpeg(r,{});
                std::string_view frame=body;
                if (cmd.preview) frame=previewJpeg(frame);
                assert(!frame.empty());
                Input last = cmd.count ? cmd.sequence[cmd.count-1] : Input{};
                remote.transfer("frame",id,cmd.id,"ok",frame,32,error,
                                cmd.name=="step" ? hidReport(cmd.count,last) : string{});
                FT_Done_Face(han);
                FT_Done_Face(latin);
                FT_Done_FreeType(ft);
            }
            remote.disconnect();
            curl_global_cleanup();
            if (!error.empty()) puts(error.c_str());
            return (cmd.name=="screenshot" || cmd.name=="step") && error.empty() ? 0 : 7;
        }
        auto request = remote.poll(sessionId(seed), argv[3], r.json(), error);
        if (argc == 5 && string(argv[4])=="--exercise" && error.empty()) {
            Connection ui{"https://192.0.2.10:9444","Windows 通信测试",true,true};
            if (request.name=="input") {
                ui.board.apply(request.pad,true);
                auto doc = r.json();
                doc.resize(doc.rfind('}'));
                remote.poll(sessionId(seed),request.id,doc+",\"board\":"+ui.board.json()+"}",error);
            } else if (request.name=="screenshot") {
                loadFonts();
                auto body = jpeg(r,ui);
                remote.transfer("frame",sessionId(seed),request.id,"ok",body,32,error);
                FT_Done_Face(han);
                FT_Done_Face(latin);
                FT_Done_FreeType(ft);
            } else {
                remote.disconnect();
                curl_global_cleanup();
                return 9;
            }
        }
        remote.disconnect();
        curl_global_cleanup();
        std::printf("%s", error.empty() ? request.id.c_str() : error.c_str());
        return error.empty() ? 0 : 4;
    }
    if (argc != 1) return 2;
    capture("docs/screens/report.png", r, {});
    r.rows[5].state = State::Pass;
    r.rows[5].detail = "摇杆回读正常";
    Connection ui{"https://192.0.2.10:9444","截图、手柄、开发目录与测试程序",true,true};
    ui.update = "已是最新版  /  " NXB_VERSION;
    ui.remoteUpdatable = true;
    ui.power = "外接供电";
    Connection ready = ui;
    ready.power = "电池";
    ready.enabled = ready.online = false;
    ready.message.clear();
    capture("docs/screens/remote-ready.png",r,ready);
    ready.enabled = true;
    ready.message = "正在连接，按 Y 可断开";
    capture("docs/screens/remote-connecting.png",r,ready);
    ui.awake = AwakeState::Active;
    capture("docs/screens/remote.png",r,ui);
    Connection failed = ui;
    failed.awake = AwakeState::Failed;
    failed.power = "供电异常";
    capture("docs/screens/awake-failed.png",r,failed);
    ui.board.apply({16385,20000,0,-10000,21000,120},true);
    capture("docs/screens/controller.png",r,ui);
    ui.board.visible = ui.enabled = ui.online = false;
    ui.awake = AwakeState::Off;
    ui.message = "远程已关闭";
    ui.modulePage = true;
    capture("docs/screens/background.png",r,ui);
    ui.confirmAutoConnect = true;
    capture("docs/screens/auto-confirm.png",r,ui);
    ui.confirmAutoConnect = false;
    ui.autoConnect = true;
    capture("docs/screens/auto-pairing.png",r,ui);
    ui.autoPaired = true;
    capture("docs/screens/auto-enabled.png",r,ui);
    ui.moduleStarted = true;
    ui.moduleStatus = "正在启动后台模块";
    capture("docs/screens/starting.png",r,ui);
    ui.moduleOnline = true;
    ui.moduleStatus = "中继已连接，等待退出";
    capture("docs/screens/handoff.png",r,ui);
    ui.managing = true;
    ui.moduleStatus = "已连接，远程操作已暂停";
    capture("docs/screens/manage.png",r,ui);
    ui.autoConnect = ui.autoPaired = false;
    capture("docs/screens/auto-disabled.png",r,ui);
    ui.modulePage = ui.moduleStarted = ui.moduleOnline = ui.managing = false;
    ui.message = "本次后台调试已结束";
    capture("docs/screens/stopped.png",r,ui);
    ui.autoConnect = ui.autoPaired = true;
    capture("docs/screens/auto-home.png",r,ui);
    ui.autoConnect = ui.autoPaired = false;
    ui.update = "发现 0.0.27   按 L 查看";
    ui.candidate = "0.0.27";
    capture("docs/screens/available.png",r,ui);
    ui.confirm = true;
    capture("docs/screens/update.png",r,ui);
    ui.confirm = false;
    ui.installing = true;
    capture("docs/screens/install.png",r,ui);
    ui.enabled = ui.online = ui.remoteInstalling = true;
    ui.awake = AwakeState::Active;
    ui.message = "已收到远程升级请求";
    ui.update = "正在下载并验证 0.0.27";
    capture("docs/screens/remote-install.png",r,ui);
    FT_Done_Face(han);
    FT_Done_Face(latin);
    FT_Done_FreeType(ft);
    return 0;
}
