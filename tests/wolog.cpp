#include "wolog.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <sodium.h>
using namespace std;
int main() {
    namespace fs=std::filesystem;
    using nxb::readWoLog;
    fs::path root="WoPlay/Fronter/logs";
    assert(readWoLog("wolog list\n")[0]=='!');
    fs::create_directories(root/"gba");
    ofstream(root/"frontend.log",ios::binary)<<"current";
    ofstream(root/"gba/mgba.log.previous",ios::binary)<<"old";
    ofstream(root/"gba.log",ios::binary)<<"flat";
    ofstream(root/"migration.log")<<"skipped";
    ofstream(root/"cfg.ini")<<"skipped";
    string data(2*1024*1024,'x');
    data[65536]='\0';
    ofstream(root/"gba/mgba.log",ios::binary)<<data;
    auto list=readWoLog("wolog list\n");
    assert(list.find("frontend.log 7 ")!=string::npos && list.find("gba/mgba.log 2097152 ")!=string::npos);
    assert(list.find("migration")==string::npos && list.find("cfg.ini")==string::npos);
    assert(readWoLog("wolog read gba.log 0 4\n")=="+flat");
    assert(readWoLog("wolog read gba/mgba.log.previous 0 3\n")=="+old");
    assert(readWoLog("wolog read gba/mgba.log 65536 65536\n")=="+"+data.substr(65536,65536));
    unsigned char digest[32]; char hex[65];
    crypto_hash_sha256(digest,reinterpret_cast<const unsigned char*>(data.data()),data.size());
    assert(readWoLog("wolog hash gba/mgba.log 2097152\n")==string("+")+sodium_bin2hex(hex,65,digest,32));
    assert(readWoLog("wolog read frontend.log 0 8\n")=="!log_changed");
    for (auto name:{"../foo.log","x/y/z.log","cfg.ini","gba\\mgba.log","/test.log",
                    "migration.log","./frontend.log","gba/../frontend.log","file.log.bak","sdmc:/a.log"})
        assert(readWoLog(string("wolog read ")+name+" 0 0\n")[0]=='!');
    for (auto cmd:{"wolog read frontend.log 0 65537\n","wolog read frontend.log -1 1\n",
                  "wolog hash frontend.log 2097153\n","wolog read frontend.log 0 1\nx\n","wolog write x\n"})
        assert(readWoLog(cmd)[0]=='!');
}
