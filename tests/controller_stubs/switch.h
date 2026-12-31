#pragma once
// Minimal HID/HDLS shim for tests/controller.cpp only.
#include <cassert>
#include <cstdint>
#include <stddef.h>
using u8 = uint8_t;
using u64 = uint64_t;
using HidNpadIdType = int;
using HiddbgHdlsSessionId = int;
using HiddbgHdlsHandle = int;
constexpr int HidNpadStyleTag_NpadFullKey = 1, HidNpadAttribute_IsConnected = 1;
constexpr int HidDeviceType_FullKey3 = 1, HidNpadInterfaceType_Bluetooth = 1;
struct HiddbgHdlsDeviceInfo { int deviceType, npadInterfaceType; unsigned singleColorBody; };
struct Stick { int x, y; };
struct HiddbgHdlsState { unsigned battery_level; u64 buttons; Stick analog_stick_l, analog_stick_r; };
struct HidNpadFullKeyState {
    u64 sampling_number, buttons;
    Stick analog_stick_l, analog_stick_r;
    unsigned attributes;
};

struct Mock {
    int opened, closed, buffers, releases, attached, detached;
    bool failNextSet;
    HiddbgHdlsState last;
    HidNpadFullKeyState slots[8];
    void sample(int slot, u64 sequence, u64 buttons) {
        slots[slot] = {sequence, buttons, {}, {}, HidNpadAttribute_IsConnected};
    }
    void checkClosed() const {
        assert(opened==1 && closed==1 && buffers==1 && releases==1 && attached==1 && detached==1);
        assert(!last.buttons && !last.analog_stick_l.x && !last.analog_stick_l.y &&
               !last.analog_stick_r.x && !last.analog_stick_r.y);
    }
};
inline Mock mock{};
inline bool R_SUCCEEDED(int rc) { return !rc; }
inline bool R_FAILED(int rc) { return rc; }
inline bool hosversionBefore(int,int,int) { return false; }
inline int hiddbgInitialize() { ++mock.opened; return 0; }
inline void hiddbgExit() { ++mock.closed; }
inline int hiddbgAttachHdlsWorkBuffer(int*,void*,size_t) { ++mock.buffers; return 0; }
inline int hiddbgReleaseHdlsWorkBuffer(int) { ++mock.releases; return 0; }
inline int hiddbgAttachHdlsVirtualDevice(int*,const HiddbgHdlsDeviceInfo*) { ++mock.attached; return 0; }
inline int hiddbgDetachHdlsVirtualDevice(int) { ++mock.detached; return 0; }
inline int hiddbgSetHdlsState(int, const HiddbgHdlsState* state) {
    if (mock.failNextSet) { mock.failNextSet=false; return 1; }
    mock.last = *state;
    return 0;
}
inline int hidGetNpadStyleSet(int id) { return mock.slots[id].attributes ? HidNpadStyleTag_NpadFullKey : 0; }
inline size_t hidGetNpadStatesFullKey(int id, HidNpadFullKeyState* out, size_t) {
    *out = mock.slots[id];
    return 1;
}
