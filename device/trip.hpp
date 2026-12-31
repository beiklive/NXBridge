#pragma once
#include "autoconnect.hpp"
namespace nxb {
struct Trip {
    BootRecord pairing{};
    uint64_t pid{}, issued{};
    char run[16]{}, digest[64]{}, phase{};
    uint32_t failure=0;
    string id() const { return string(run,sizeof(run)); }
    string hash() const { return string(digest,sizeof(digest)); }
    string path() const { return string(Root)+"/work/builds/"+hash()+".nro"; }
    bool write(char state);
    bool load();
    bool matches(const Remote& remote) const;
    string json() const;
    void saveSummary() const;
};
void clearTrip();
bool startTrip(const string& command, const string& session, const Remote& remote, Trip& trip);
}
