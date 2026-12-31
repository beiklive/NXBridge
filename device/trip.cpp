#include <switch.h>
#include "trip.hpp"
#include <sys/stat.h>
namespace nxb {
namespace {
constexpr auto file="sdmc:/switch/NXBridge/target.bin";
uint64_t ms() { return armTicksToNs(armGetSystemTick())/1000000; }
bool hexDigits(const string& value) {
    return value.find_first_not_of("0123456789abcdef")==string::npos;
}
}
void clearTrip() { remove(file); }
bool Trip::load() {
    auto* f=fopen(file,"rb");
    if (!f) return false;
    bool ok=fread(this,1,sizeof(*this),f)==sizeof(*this) && fgetc(f)==EOF && !ferror(f);
    fclose(f);
    return ok && hexDigits(id()) && hexDigits(hash()) && (phase=='L'||phase=='R'||phase=='D');
}
bool Trip::matches(const Remote& remote) const {
    BootRecord actual{};
    u64 current{};
    return ms()-issued<90000 && R_SUCCEEDED(svcGetProcessId(&current,CUR_PROCESS_HANDLE)) &&
        current==pid && pairingRecord(remote,actual) && pairing==actual;
}
bool Trip::write(char state) {
    phase=state;
    issued=ms();
    auto* f=fopen(file,"wb");
    if (!f) return false;
    bool ok=fwrite(this,1,sizeof(*this),f)==sizeof(*this);
    return !fclose(f) && ok;
}
string Trip::json() const {
    return "{\"id\":\""+id()+"\",\"sha256\":\""+hash()+"\",\"failure\":"+std::to_string(failure)+",\"state\":\""+
        (phase=='D' ? "returned" : "interrupted")+"\"}";
}
void Trip::saveSummary() const {
    string dir=string(Root)+"/work/results";
    mkdir(dir.c_str(),0755);
    auto* f=fopen((dir+"/"+id()+".json").c_str(),"wb");
    if (!f) return;
    fprintf(f,"%s\n",json().c_str());
    fclose(f);
}
}
