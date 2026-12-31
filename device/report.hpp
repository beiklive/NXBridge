#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace nxb {
using std::string;
constexpr auto Root = "sdmc:/switch/NXBridge";
enum class State { Pending, Pass, Open, Failed, Skip };
struct Check {
    string key, label;
    State state = State::Pending;
    string detail = "";
};
struct Report {
    string run, model = "Switch", firmware = "?", mode = "?", battery = "--";
    string power = "unknown";
    int applet = -1;
    bool atmosphere = false;
    bool complete = false;
    bool saved = false;
    string checkpoint = "starting";
    string image;
    std::vector<Check> rows {
        {"system",  "系统信息"}, {"network", "网络检查"},
        {"storage", "SD 卡读写"}, {"loader", "NRO 切换"},
        {"capture", "系统截图"}, {"pad", "虚拟手柄"},
        {"process", "进程查询"}, {"power", "电源服务"}
    };
    std::vector<Check> evidence;
    Check& row(const string& key);
    bool result(const string& key, uint32_t code, const string& detail = "");
    string json() const;
};
string hex32(uint32_t code);
const char* name(State state);
}
