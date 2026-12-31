#pragma once
#include <cstdint>
#include <string>

namespace nxb {
// Activity notifications only reset the current idle timer. They do not set a
// persistent policy, block the power button, or leave a lock after an exit.
struct KeepAwake {
    static constexpr uint64_t IntervalMs=20000;
    uint64_t next=0, reports=0;
    uint32_t result=0;
    bool active() const { return next && result==0; }

    template<typename Notify>
    void tick(uint64_t now, bool wanted, Notify notify) {
        if (!wanted) { *this={}; return; }
        if (now<next) return;
        result=notify();
        if (!result) ++reports;
        next=now+(result ? 5000 : IntervalMs);
    }

    std::string json() const {
        using std::to_string;
        return std::string("{\"active\":")+(active() ? "true" : "false")+
            ",\"reports\":"+to_string(reports)+",\"result\":"+
            (next ? to_string(result) : "null")+"}";
    }
};
}
