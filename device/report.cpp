#include "report.hpp"
#include <cstdio>
#include <cstdlib>

namespace nxb {
const char* name(State state) {
    switch (state) {
    case State::Pass: return "verified";
    case State::Open: return "interface_only";
    case State::Failed: return "failed";
    case State::Skip: return "skipped";
    default: return "pending";
    }
}

string hex32(uint32_t code) {
    char s[16];
    std::snprintf(s, sizeof(s), "0x%08X", unsigned(code));
    return s;
}

Check& Report::row(const string& key) {
    for (auto& r : rows) if (r.key == key) return r;
    std::abort();
}

bool Report::result(const string& key, uint32_t code, const string& detail) {
    evidence.push_back({key, hex32(code), code ? State::Failed : State::Pass, detail});
    return code == 0;
}

static string quote(const string& text) {
    string s = "\"";
    for (unsigned char c : text) {
        if (c < 32) {
            char escape[8];
            std::snprintf(escape, sizeof(escape), "\\u%04x", unsigned(c));
            s += escape;
        } else {
            if (c == '"' || c == '\\') s += '\\';
            s += char(c);
        }
    }
    return s + '"';
}

string Report::json() const {
    string s = "{\n  \"schema\":1,\"version\":\"" NXB_VERSION "\",\"scope\":\"foreground_nro\","
        "\"run\":" + quote(run) + ",\"complete\":" + (complete ? "true" : "false") +
        ",\"checkpoint\":" + quote(checkpoint) + ",\n  \"model\":" + quote(model) +
        ",\"hos\":" + quote(firmware) + ",\"atmosphere\":" + (atmosphere ? "true" : "false") +
        ",\"mode\":" + quote(mode) + ",\"applet_type\":" + std::to_string(applet) +
        ",\"battery\":" + quote(battery) + ",\"power_source\":" + quote(power) +
        ",\"screenshot\":" + quote(image);
    auto append = [&](const char* section, const std::vector<Check>& checks, bool calls) {
        s += ",\n  " + quote(section) + ":[";
        bool first = true;
        for (auto& c : checks) {
            if (!first) s += ',';
            first = false;
            s += "\n    {\"id\":" + quote(c.key) + ",\"status\":" + quote(name(c.state)) +
                 ",\"detail\":" + quote(c.detail);
            if (calls) s += ",\"code\":" + quote(c.label);
            s += '}';
        }
        s += "\n  ]";
    };
    append("checks", rows, false);
    append("calls", evidence, true);
    return s + ",\n  \"not_tested\":[\"background_service\",\"cold_launch\",\"terminate\","
               "\"reboot\",\"gdb_attach\",\"cross_app_input\"]\n}\n";
}
}
