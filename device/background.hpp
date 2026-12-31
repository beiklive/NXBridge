#pragma once
#include <switch.h>
#include <cstdio>
#include <string>
namespace nxb {
constexpr u64 ModuleId = 0x42000000004e5842ULL;
constexpr auto Permit = "sdmc:/switch/NXBridge/session.bin";
constexpr auto Feedback = "sdmc:/switch/NXBridge/module.txt";
constexpr auto Handoff = "sdmc:/switch/NXBridge/handoff.bin";
constexpr auto Launch = "sdmc:/switch/NXBridge/launch.bin";
constexpr auto Park = "sdmc:/switch/NXBridge/park.bin";
constexpr auto BridgePid = "sdmc:/switch/NXBridge/bridge-pid.bin";
inline u64 ticksMs() { return armTicksToNs(armGetSystemTick()) / 1000000; }
inline u64 permit(const char* path=Permit) {
    u64 value = 0;
    FILE* f = fopen(path,"rb");
    if (f) {
        if (fread(&value,sizeof(value),1,f) != 1 || fgetc(f)!=EOF || ferror(f)) value = 0;
        fclose(f);
    }
    return value;
}
inline bool writeMarker(const char* path, u64 token) {
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(&token, sizeof(token), 1, f) == 1;
    return fclose(f) == 0 && ok && token && permit(path)==token;
}
bool autoConnectEnabled();
bool autoConnectPaired();
std::string refreshAutoModule();
std::string setAutoConnect(bool enabled);
std::string startModule(bool parked=false);
std::string prepareModule();
bool parkModule();
std::string moduleFeedback();
bool handoffModule(u64 bridgePid=0);
void revokeModule();
bool moduleRunning();
bool manageModule();
std::string stopLocalModule();
}
