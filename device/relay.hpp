#pragma once
#include "report.hpp"
#include <curl/curl.h>
#include <array>
#include <string_view>
namespace nxb {
string sessionId(uint64_t value);
struct Input {
    int buttons = 0, lx = 0, ly = 0, rx = 0, ry = 0, ms = 120;
};
struct Command {
    string name, id;
    string version, sha;
    string work;
    Input pad;
    bool waited = false;
    // A native step can also be a capture with no controls.
    bool preview = false;
    int settle = 0, gap = 0, count = 0;
    std::array<Input, 8> sequence{};
};
bool parseCommand(const string& response, Command& out);
struct Remote {
    Remote() = default;
    Remote(const Remote&) = delete;
    Remote& operator=(const Remote&) = delete;
    ~Remote() { disconnect(); }
    string origin, secret, caFile;
#ifdef __SWITCH__
    mutable struct LanEndpoint* endpoint=nullptr;
    bool lan=false;
    bool setLan(bool enabled);
#endif
    bool waitForWork = false;
    bool nativeSteps = false;
    bool signedUpdate = false;
    bool workspace = false;
    bool systemKeys = false;
    void disconnect() const;
    bool read(const string& file);
    string transfer(const string& endpoint, const string& session, const string& ack,
                    const string& result, std::string_view body, size_t limit, string& error,
                    const string& observed = {}) const;
    Command poll(const string& session, const string& ack, const string& json,
                 string& error, const string& result = "ok") const;
private:
    // Each Remote is owned by one serial network worker.
    mutable CURL* connection = nullptr;
};
}
