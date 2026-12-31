#pragma once
#include "controller.hpp"

namespace nxb {
// Advance one local operation at a time so the foreground loop still handles
// focus changes and the module still checks its application/session gate.
class StepRunner {
    int index = -1;
    u64 due = 0, deadline = 0;
public:
    bool active() const { return index >= 0; }
    bool lastInput(const Command& cmd) const { return active() && index==cmd.count; }
    void start(u64 now) { index = 0; due = now; deadline = now + 6000; }
    void cancel(Controller& pad) { index = -1; pad.cancel(); }
    void afterDraw(u64 now) {
        // Let the just-submitted framebuffer reach scanout before capture.
        if (due < now + 20) due = now + 20;
    }
    string tick(Controller& pad, const Command& cmd, u64 now, Input& observed) {
        if (!active()) return "inactive";
        if (now > deadline) { cancel(pad); return "step_timeout"; }
        if (now < due) return {};
        if (index == cmd.count) {
            index = -1;
            return "capture";
        }
        if (!pad.active()) {
            auto error=pad.begin(cmd.sequence[index],now);
            if (!error.empty()) { cancel(pad); return error; }
        }
        const auto result=pad.tick(now,observed,index+1<cmd.count);
        if (result.empty()) return {};
        if (result!="ok") { cancel(pad); return result; }
        ++index;
        due = now + (index == cmd.count ? cmd.settle : cmd.gap);
        return "input";
    }
};
}
