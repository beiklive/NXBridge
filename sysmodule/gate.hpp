#pragma once
#include <cstdint>
#include "relay.hpp"
#include "keep_awake.hpp"

namespace nxb {
enum class Phase : uint32_t { Handoff, Waiting, Armed, Stopped, Parked };

struct SessionState {
    uint32_t revision = 0;
    Phase phase = Phase::Handoff;
    bool armed() const { return phase == Phase::Armed; }
};

// A manually launched module is already a debugging session. An auto-started
// module needs an actual operation for this application before it affects idle.
struct BackgroundActivity {
    KeepAwake awake;
    bool debugging=false;

    void begin(bool automatic) {
        awake={};
        debugging=!automatic;
    }
    template<typename Notify>
    void poll(uint64_t now, bool armed, bool online, const string& command, Notify notify) {
        if (armed && online && (command=="step" || command=="screenshot" || command=="input"))
            debugging=true;
        awake.tick(now,armed && online && debugging,notify);
    }
};

// The NRO or an approved boot creates a new local session. Changing targets discards in-flight commands
// but does not require another key press. Stopping is final for this launch.
struct Gate {
    SessionState state{};
    uint64_t pid = 0;

    void sample(bool handed, uint64_t application, bool stop, bool parked=false, bool known=true) {
        if (state.phase == Phase::Stopped) return;
        const auto target = handed && !stop ? application : 0;
        const auto next = stop ? Phase::Stopped : parked ? Phase::Parked : !handed ? Phase::Handoff :
                          known ? Phase::Armed : Phase::Waiting;
        if (next != state.phase || target != pid) ++state.revision;
        state.phase = next;
        pid = target;
    }
};

inline string hidReport(int count, const Input& pad) {
    using std::to_string;
    return R"({"count":)"+to_string(count)+R"(,"buttons":)"+to_string(pad.buttons)+
        R"(,"axes":[)"+to_string(pad.lx)+","+to_string(pad.ly)+","+to_string(pad.rx)+","+to_string(pad.ry)+"]}";
}

inline string residentReport(const string& session, Phase phase,
                             uint64_t uptime, int count, const Input& pad, bool automatic=false,
                             const KeepAwake& awake={}, uint64_t pid=0, const string& program="",
                             bool bridge=false) {
    using std::to_string;
    const char* states[]{"handoff","no_application","armed","stopped","parked"};
    return R"({"schema":1,"complete":true,"scope":"sysmodule","checks":[],"version":")" NXB_VERSION
        R"(","run":")"+session+R"(","armed":)"+(phase == Phase::Armed ? "true":"false")+
        R"(,"authorization":"local_session","phase":")"+states[static_cast<unsigned>(phase)]+
        R"(","startup":")"+(automatic ? "boot" : "manual")+R"(","remaining":null,"uptime":)"+to_string(uptime)+
        R"(,"system_keys":1,"wolog":1,"extended_pad":1,"pid":)"+to_string(pid)+
        R"(,"program_id":")"+program+R"(","bridge_suspended":)"+(bridge?"true":"false")+
        R"(,"keep_awake":)"+awake.json()+R"(,"hid":)"+hidReport(count,pad)+"}";
}
}
