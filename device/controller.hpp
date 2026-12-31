#pragma once
#include <switch.h>
#include "relay.hpp"

namespace nxb {
// A batch can retain one neutral virtual controller between consecutive inputs.
class Controller {
    HiddbgHdlsSessionId session{};
    HiddbgHdlsHandle handle{};
    HiddbgHdlsState desired{};
    bool initialized = false, buffer = false, attached = false;
    bool pressing = false, confirmed = false;
    unsigned occupied = 0;
    int slot = -1;
    u64 issued = 0, firstSeen = 0, lastSample = 0;
    Input sample{};

    static bool readSlot(int index, HidNpadFullKeyState& state) {
        auto id = static_cast<HidNpadIdType>(index);
        return (hidGetNpadStyleSet(id) & HidNpadStyleTag_NpadFullKey) &&
               hidGetNpadStatesFullKey(id,&state,1) &&
               (state.attributes & HidNpadAttribute_IsConnected);
    }

    static bool matches(const HidNpadFullKeyState& state, const HiddbgHdlsState& target) {
        return (state.buttons & 0xffff) == target.buttons &&
               state.analog_stick_l.x == target.analog_stick_l.x &&
               state.analog_stick_l.y == target.analog_stick_l.y &&
               state.analog_stick_r.x == target.analog_stick_r.x &&
               state.analog_stick_r.y == target.analog_stick_r.y;
    }

    bool release() {
        HiddbgHdlsState idle{};
        idle.battery_level = 4;
        return R_SUCCEEDED(hiddbgSetHdlsState(handle, &idle));
    }

    string close(const string& result) {
        bool ok = true;
        if (attached) {
            ok = release();
            if (R_FAILED(hiddbgDetachHdlsVirtualDevice(handle))) ok = false;
        }
        if (buffer && R_FAILED(hiddbgReleaseHdlsWorkBuffer(session))) ok = false;
        if (initialized) hiddbgExit();
        initialized = buffer = attached = pressing = confirmed = false;
        slot = -1;
        return ok ? result : "pad_cleanup";
    }

    string attach() {
        if (R_FAILED(hiddbgInitialize())) return "hid_debug";
        initialized = true;
        alignas(4096) static u8 work[4096];
        if (R_FAILED(hiddbgAttachHdlsWorkBuffer(&session, work, sizeof(work)))) return close("pad_buffer");
        buffer = true;
        occupied = 0;
        for (int i=0;i<8;i++)
            if (hidGetNpadStyleSet(static_cast<HidNpadIdType>(i))) occupied |= 1u << i;
        HiddbgHdlsDeviceInfo info{};
        info.deviceType = HidDeviceType_FullKey3;
        info.npadInterfaceType = HidNpadInterfaceType_Bluetooth;
        info.singleColorBody = 0xff827224;
        if (R_FAILED(hiddbgAttachHdlsVirtualDevice(&handle,&info))) return close("pad_attach");
        attached = true;
        return {};
    }
public:
    Controller() = default;
    Controller(const Controller&) = delete;
    Controller& operator=(const Controller&) = delete;
    bool active() const { return pressing; }
    void cancel() { close("cancelled"); }
    ~Controller() { cancel(); }

    // System buttons never appear in Npad FullKey readback. Report dispatch
    // separately from the actual resulting image.
    template<class Valid, class Sleep>
    string systemButton(u64 button, Valid valid, Sleep sleep) {
        if (attached || !valid()) return "locked";
        auto error=attach();
        if (!error.empty()) return error;
        if (!release()) return close("pad_neutral");
        sleep(100);
        if (!valid()) return close("locked");
        HiddbgHdlsState press{};
        press.battery_level=4;
        press.buttons=button;
        if (R_FAILED(hiddbgSetHdlsState(handle,&press))) return close("pad_set");
        sleep(110);
        if (!release()) return close("pad_release");
        sleep(70);
        return close("sent");
    }

    string begin(Input input, u64 now) {
        if (hosversionBefore(7,0,0) || active()) return close("pad_unavailable");
        if (!attached) {
            auto error = attach();
            if (!error.empty()) return error;
        } else {
            // The batch gap must contain a new neutral sample, even for the same key twice.
            HidNpadFullKeyState state{};
            if (slot < 0 || !readSlot(slot,state) || state.sampling_number <= lastSample ||
                !matches(state,{})) return close("pad_neutral");
            lastSample = state.sampling_number;
        }
        desired = {};
        desired.battery_level = 4;
        desired.buttons = input.buttons;
        desired.analog_stick_l = {input.lx,input.ly};
        desired.analog_stick_r = {input.rx,input.ry};
        sample = input;
        issued = now;
        pressing = true;
        confirmed = false;
        return {};
    }

    string tick(u64 now, Input& observed, bool keepAttached = false) {
        if (!active()) return close("pad_inactive");
        if (now-issued > 1000u+unsigned(sample.ms)) return close("pad_timeout");
        if (confirmed && now-firstSeen >= unsigned(sample.ms)) {
            observed = sample;
            if (!keepAttached) return close("ok");
            if (!release()) return close("pad_release");
            pressing = false;
            return "ok";
        }
        if (R_FAILED(hiddbgSetHdlsState(handle,&desired))) return close("pad_set");
        for (int i=0; i<8 && !confirmed; ++i) {
            if ((occupied & (1u<<i)) || (slot >= 0 && i != slot)) continue;
            HidNpadFullKeyState state{};
            if (!readSlot(i,state) || (slot >= 0 && state.sampling_number <= lastSample) ||
                !matches(state,desired)) continue;
            slot = i;
            lastSample = state.sampling_number;
            firstSeen = now;
            confirmed = true;
        }
        if (!confirmed && now-issued > 950) return close("pad_readback");
        return {};
    }
};
}
