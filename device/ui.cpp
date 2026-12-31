#include "ui.hpp"
#include <algorithm>

namespace nxb {
namespace {
using Color = uint32_t;
constexpr Color rgb(Color c) {
    return 0xff000000 | ((c & 255) << 16) | (c & 0xff00) | (c >> 16);
}
constexpr auto paper = rgb(0xf3f6fa), ink = rgb(0x142844), muted = rgb(0x536780),
    teal = rgb(0x007963), blue = rgb(0x235cc2), red = rgb(0xb53228),
    line = rgb(0xdce4ed), white = rgb(0xffffff), mint = rgb(0x64e9cc);
struct Canvas {
    Color* pixels;
    int stride;
    FT_Face latin, han;

    void box(int x, int y, int w, int h, Color c) {
        for (int j = y; j < y+h; ++j)
            std::fill_n(pixels+j*stride+x, w, c);
    }
    void text(int x, int y, int size, Color color, const string& s, int limit = 1248) {
        FT_Set_Pixel_Sizes(latin, 0, size);
        FT_Set_Pixel_Sizes(han, 0, size);
        for (size_t i=0; i<s.size();) {
            unsigned cp = uint8_t(s[i++]);
            if (cp >= 128) {
                int extra = cp < 224 ? 1 : cp < 240 ? 2 : 3;
                cp &= 63 >> extra;
                while (extra-- && i < s.size()) cp = (cp << 6) | (s[i++] & 63);
            }
            FT_Face face = cp < 128 ? latin : han;
            if (FT_Load_Char(face, cp, FT_LOAD_RENDER)) continue;
            auto g = face->glyph;
            int advance = int(g->advance.x >> 6);
            if (x+advance > limit) break;
            auto& b = g->bitmap;
            for (unsigned v=0; v<b.rows; ++v) {
                int py = y-g->bitmap_top+int(v);
                if (py<0 || py>=720) continue;
                for (unsigned u=0; u<b.width; ++u) {
                    int px = x+g->bitmap_left+int(u);
                    if (px<0 || px>=1280) continue;
                    auto& dest = pixels[py*stride+px];
                    unsigned alpha = b.buffer[v*b.pitch+u];
                    unsigned out = 0xff000000;
                    for (int k : {0,8,16})
                        out |= ((((color>>k)&255)*alpha+((dest>>k)&255)*(255-alpha))/255)<<k;
                    dest = out;
                }
            }
            x += advance;
        }
    }
};
}

void Board::apply(const Input& input, bool fromRemote) {
    visible = true;
    ++count;
    last = input;
    source = fromRemote ? "远程手柄  /  HID 回读" : "本机手柄";
    int dx = ((input.buttons & 16384) || input.lx > 12000) -
             ((input.buttons & 4096) || input.lx < -12000);
    int dy = ((input.buttons & 32768) || input.ly < -12000) -
             ((input.buttons & 8192) || input.ly > 12000);
    cell = (cell/5 + 3 + dy)%3*5 + (cell%5 + 5 + dx)%5;
    if (input.buttons & 1) marked ^= 1 << cell;
    if (input.buttons & 2) marked = 0;
    if (input.buttons & 4) cell = 7;
}

string Board::json() const {
    return string("{\"visible\":") + (visible ? "true" : "false") +
        ",\"count\":" + std::to_string(count) + ",\"cell\":" + std::to_string(cell+1) +
        ",\"marked\":" + std::to_string(marked) + ",\"buttons\":" + std::to_string(last.buttons) +
        ",\"axes\":[" + std::to_string(last.lx) + "," + std::to_string(last.ly) + "," +
        std::to_string(last.rx) + "," + std::to_string(last.ry) + "]}";
}

static void drawBoard(Canvas& c, const Board& board) {
    c.text(48,150,36,ink,"手柄测试");
    c.text(264,147,21,teal,board.source + "    #" + std::to_string(board.count));
    c.box(48,180,762,434,white);
    c.box(48,180,762,3,ink);
    for (int i=0;i<15;++i) {
        int x=70+(i%5)*145, y=201+(i/5)*91;
        bool marked = board.marked & (1<<i), active = board.cell == i;
        c.box(x,y,136,82,active ? blue : marked ? teal : paper);
        c.text(x+16,y+51,27,(active || marked) ? white : ink,std::to_string(i+1));
        if (marked) c.box(x+102,y+32,16,16,mint);
    }
    auto axis = [&](int x, const string& label, int ax, int ay) {
        c.box(x,495,78,78,paper);
        c.box(x+38,498,2,72,line);
        c.box(x+3,533,72,2,line);
        c.box(x+33+ax*30/32767,528-ay*30/32767,12,12,teal);
        c.text(x+94,520,19,muted,label);
        c.text(x+94,554,20,ink,std::to_string(ax)+" / "+std::to_string(ay));
    };
    const auto& last = board.last;
    axis(72,"左摇杆",last.lx,last.ly);
    axis(436,"右摇杆",last.rx,last.ry);
    const char* keys[]={"A","B","X","Y","L3","R3","L","R","ZL","ZR","+","-","LEFT","UP","RIGHT","DOWN"};
    string pressed;
    for (int i=0;i<16;i++) if (last.buttons & (1<<i)) pressed += string(keys[i])+" ";
    c.text(72,600,18,blue,pressed.empty() ? "方向键移动    A 标记    B 清空    X 回中" : pressed,780);
}

void draw(uint32_t* pixels, int stride, FT_Face latin, FT_Face han, const Report& r, const Connection& remote) {
    Canvas c{pixels,stride,latin,han};
    c.box(0,0,1280,720,paper);
    c.box(0,0,1280,84,ink);
    for (int i=0; i<3; ++i) c.box(49+i*12,28-i*4,7,28+i*4,mint);
    c.text(100,55,34,white,"NXBridge");
    c.text(285,52,20,mint,"PROBE   /   " NXB_VERSION);
    if (remote.autoConnect && !remote.modulePage) {
        c.box(472,24,186,36,remote.autoPaired ? mint : white);
        c.text(488,49,19,remote.autoPaired ? ink : red,
            remote.autoPaired ? "开机自动连接已开" : "开机连接需重配");
    }
    c.text(707,51,22,white,r.model,890);
    c.text(899,51,22,white,r.mode,1050);
    if (!remote.power.empty()) c.text(1066,50,18,white,remote.power,1146);
    c.text(1154,51,22,mint,r.battery);

    if (remote.modulePage) {
        c.text(48,150,35,ink,"跨应用调试");
        c.text(847,147,20,muted,"BACKGROUND   /   SYSMODULE");
        c.box(48,180,762,434,remote.confirmAutoConnect ? ink : white);
        if (remote.confirmAutoConnect) {
            c.box(48,180,762,4,mint);
            c.text(80,244,30,white,"允许开机自动连接？");
            c.text(80,296,22,white,"每次启动 Atmosphère 后，后台会自动连接到");
            c.text(80,340,remote.server.size()>38 ? 18 : 23,mint,remote.server,784);
            c.box(80,373,696,1,muted);
            c.text(80,422,22,white,"打开应用后，配对的调试端可以截图和操作手柄。");
            c.text(80,463,22,white,"每个应用首次收到远程操作后，在线期间屏幕常亮。");
            c.text(80,526,20,mint,"结束本次调试后，下次开机仍会自动连接。");
            c.text(80,568,20,white,"随时可在本页按 Y 关闭开机自动连接。");
        } else {
            c.box(48,180,762,3,ink);
            c.text(78,230,26,ink,remote.managing ? "管理本次后台调试" : "本次后台调试");
            c.text(344,229,18,muted,"会话不限时，切换应用后自动继续");
            c.text(78,273,21,muted,remote.managing ? "管理页已暂停远程操作，后台模块仍在运行。" :
                "退出后，配对的调试端可以截图和操作手柄。");
            c.text(78,310,19,teal,"手动启动后，在线且可远程操作时屏幕常亮。");
            c.text(78,343,19,teal,"开机自启时，每个应用首次收到远程操作后，在线期间屏幕常亮。");
            c.box(78,366,698,1,line);
            c.text(78,409,23,ink,remote.managing ? "+    退出管理页，继续调试" : "1    按 A 启动，等待中继连接。");
            c.text(78,466,23,ink,remote.managing ? "B    结束本次调试，返回探测页" : "2    按 + 退出，打开要调试的应用。");
            c.text(78,523,23,ink,"同时按机身加减键可结束本次调试。");
            c.text(78,582,18,muted,"调试期间可能截到系统浮窗。处理私人信息前请先关闭调试。");
        }
        c.box(847,180,385,3,ink);
        c.text(847,235,24,ink,"后台状态");
        c.text(847,282,20,remote.moduleOnline ? teal : remote.moduleStarted ? blue :
            remote.moduleStatus.empty() ? muted : red,
            remote.moduleStatus.empty() ? "未启动" : remote.moduleStatus,1232);
        c.text(847,324,19,muted,remote.server.empty() ? "未配置服务器" : remote.server.substr(8),1232);
        c.box(847,357,385,1,line);
        c.text(847,407,24,ink,"开机自动连接");
        const bool needsPairing = remote.autoConnect && !remote.autoPaired;
        c.box(1134,377,98,40,needsPairing ? red : remote.autoConnect ? teal : muted);
        c.text(1153,405,20,white,needsPairing ? "待重配" : remote.autoConnect ? "已开启" : "已关闭");
        c.text(847,454,20,ink,needsPairing ? "配对已变更，自动连接已暂停" :
            remote.autoConnect ? "结束本次调试后，开机仍会连接" : "下次开机需手动启动后台");
        c.text(847,496,19,muted,needsPairing ? "按 Y 关闭后重新开启" :
            remote.confirmAutoConnect || remote.moduleStarted ? "更改开关不影响本次调试" :
            "如需现在调试，请按 A 启动");
        if (!remote.autoError.empty()) c.text(847,549,18,red,remote.autoError,1232);
        c.box(0,644,1280,76,white);
        if (remote.confirmAutoConnect) {
            c.text(48,690,22,blue,"+    确认开启");
            c.text(1032,690,22,ink,"B    取消");
            return;
        }
        c.text(48,690,22,remote.moduleStarted && !remote.moduleOnline && !remote.managing ? muted : blue,
            remote.managing ? "+    退出并继续调试" :
            remote.moduleOnline ? "+    退出并保留后台" : remote.moduleStarted ? "请等待连接" : "A    启动后台调试");
        c.text(347,690,22,blue,remote.autoConnect ? "Y    关闭开机自动连接" : "Y    开启开机自动连接");
        if (!remote.moduleStarted) c.text(714,690,22,muted,"X    停止旧版后台模块");
        c.text(1032,690,22,ink,remote.moduleStarted ? "B    结束本次调试" : "B    返回");
        return;
    }
    if (remote.board.visible) drawBoard(c,remote.board);
    else {
    c.text(48,150,36,ink,"实机能力探测");
    c.text(300,148,21,muted,r.complete ? "探测完成" : "正在探测  /  " + r.checkpoint);

    c.box(48,180,762,434,white);
    c.box(48,180,762,3,ink);
    int y=219;
    for (const auto& row : r.rows) {
        Color hue = muted;
        string label = "等待";
        switch (row.state) {
        case State::Pass: hue = teal; label = "已验证"; break;
        case State::Open: hue = blue; label = "仅接口"; break;
        case State::Failed: hue = red; label = "未通过"; break;
        case State::Skip: label = "已跳过"; break;
        case State::Pending: if (row.key == r.checkpoint) label = "探测中"; break;
        }
        c.box(72,y-15,5,16,hue);
        c.text(96,y,23,ink,row.label);
        c.text(275,y,21,hue,label);
        c.text(420,y,21,muted,row.detail,800);
        if (y<590) c.box(72,y+17,712,1,line);
        y+=54;
    }
    }
    c.text(847,147,20,muted,"FOREGROUND   /   NRO");
    auto awakeBadge = [&](int x, int y) {
        if (remote.awake == AwakeState::Off) return;
        const bool active = remote.awake == AwakeState::Active;
        c.box(x,y,108,34,active ? teal : red);
        c.text(x+18,y+24,18,white,active ? "屏幕常亮" : "常亮失败");
    };
    if (remote.online && !remote.remoteInstalling) awakeBadge(1124,122);
    c.box(847,180,385,3,ink);
    c.text(847,225,25,ink,"本机报告");
    c.text(847,266,20,muted,"/switch/NXBridge/reports/");
    c.text(847,300,19,!r.complete ? muted : r.saved ? teal : red,
        !r.complete ? "正在采集设备信息" : r.saved ? r.run + ".json" : "写入失败，请检查 SD 卡");
    c.box(847,331,385,1,line);
    c.text(847,374,25,ink,remote.lan ? "局域网调试" : "远程调试");
    c.text(1051,372,20,remote.online ? teal : muted,
        !remote.enabled ? "未连接" : remote.online ? "已连接    Y 断开" : "连接中    Y 断开");
    auto addr = remote.server.empty() ? "未配置 remote.conf" : remote.server.substr(8);
    c.text(847,411,addr.size()>30 ? 15 : 19,muted,addr);
    c.text(847,446,19,remote.online ? teal : muted,remote.message.empty() ?
        (remote.server.empty() ? "本地模式，不上传数据" : "Y 连接后可操控手柄、截图及读写开发目录") : remote.message,1232);
    c.box(847,478,385,1,line);
    c.text(847,521,24,ink,"NXBridge 更新");
    c.text(847,559,20,blue,remote.update);
    const bool canUpgrade = remote.remoteUpdatable && !remote.server.empty();
    c.text(847,595,18,canUpgrade ? teal : muted,
        !canUpgrade ? "启动时自动检查，安装需本机确认" :
        remote.lan ? "ZR 切换至公网  /  支持签名调试" : "ZR 切换至局域网  /  支持签名调试");
    c.box(0,644,1280,76,white);
    c.box(0,644,1280,1,line);
    auto key = [&](int x, const string& k, const string& label){
        c.box(x,665,34,34,ink);
        c.text(x+9,690,21,white,k);
        c.text(x+48,690,21,ink,label);
    };
    key(48,"A",remote.board.visible ? "标记" : "重测");
    key(180,"X",remote.board.visible ? "回中" : "手柄回读");
    key(369,"R",remote.board.visible ? "探测报告" : "手柄测试");
    key(557,"Y",remote.enabled ? "断开连接" : "远程连接");
    key(745,"L",remote.candidate.empty() ? "检查更新" : "安装新版");
    key(932,"-","后台调试");
    key(1120,"+",remote.enabled && remote.online ? "交接" : "退出");
    if (remote.confirm || remote.installing || remote.remoteInstalling) {
        for (int y=0; y<720; ++y) for (int x=0; x<1280; ++x) {
            auto& pixel = pixels[y*stride+x];
            pixel = 0xff000000u | ((pixel & 0xfefefeu) >> 1);
        }
        c.box(283,211,714,292,line);
        c.box(288,216,704,282,ink);
        c.text(333,281,31,white,"NXBridge    " NXB_VERSION +
            (remote.candidate.empty() ? string{} : "   >   "+remote.candidate),954);
        if (remote.remoteInstalling) {
            c.text(333,342,23,mint,"远程签名升级中，请勿关闭程序");
            c.text(333,390,20,white,"验证并安装后，NXBridge 会自动重载并重新连接。");
            c.text(333,455,21,mint,"重新连接后，按 Y 可断开");
            awakeBadge(839,431);
            return;
        }
        c.text(333,342,23,mint,remote.installing ? "下载并验证更新，请勿关闭程序" : "安装后将尝试重新启动 NXBridge");
        c.text(333,390,20,white,"仅替换 NXBridge.nro，保留配对配置和本机报告。");
        c.text(333,455,21,mint,remote.installing ? "请等待校验完成" : "A   确认安装          B   返回");
    }
}
}
