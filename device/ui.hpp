#pragma once
#include "relay.hpp"
#include <ft2build.h>
#include FT_FREETYPE_H

namespace nxb {
enum class AwakeState { Off, Active, Failed };

struct Board {
    bool visible = false;
    int cell = 7, marked = 0, count = 0;
    Input last{};
    string source = "等待输入";
    void apply(const Input& input, bool fromRemote);
    string json() const;
};
struct Connection {
    string server, message;
    bool enabled = false, online = false, lan = false;
    Board board{};
    string update = "等待检查";
    string candidate = "";
    bool confirm = false, installing = false;
    bool remoteInstalling = false, remoteUpdatable = false;
    bool modulePage = false, moduleStarted = false, moduleOnline = false;
    bool managing = false;
    string moduleStatus = "";
    bool autoConnect = false, autoPaired = false, confirmAutoConnect = false;
    string autoError = "";
    AwakeState awake = AwakeState::Off;
    string power = "";
};
void draw(uint32_t* pixels, int stride, FT_Face latin, FT_Face han, const Report& r, const Connection& remote);
}
