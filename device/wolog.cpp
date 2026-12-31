#include "wolog.hpp"
#include <algorithm>
#include <cstdio>
#include <dirent.h>
#include <sodium.h>
#include <sys/stat.h>

namespace nxb {
namespace {
using std::string;
#ifdef __SWITCH__
constexpr auto Root="sdmc:/WoPlay/Fronter/logs/";
#else
constexpr auto Root="WoPlay/Fronter/logs/";
#endif
constexpr size_t Limit=2*1024*1024, Block=64*1024;

bool component(const string& s) {
    if (s.empty() || s.size()>96 || s.front()=='.' || s.back()=='.' ||
        s.find("..")!=string::npos) return false;
    for (unsigned char c:s)
        if (!(c>='0' && c<='9') && !(c>='a' && c<='z') && !(c>='A' && c<='Z') &&
            c!='.' && c!='-' && c!='_') return false;
    return true;
}

bool logName(const string& name) {
    auto slash=name.find('/');
    if (slash!=string::npos && !component(name.substr(0,slash))) return false;
    auto file=slash==string::npos ? name : name.substr(slash+1);
    auto suffix=file.rfind(".log");
    if (suffix==string::npos || (file.substr(suffix)!=".log" && file.substr(suffix)!=".log.previous"))
        return false;
    auto id=file.substr(0,suffix);
    return component(id) && (slash!=string::npos || id!="migration");
}

bool metadata(const string& name,struct stat& s) {
    const auto path=Root+name;
#if defined(__SWITCH__) || defined(_WIN32)
    // Target SD filesystem and the MinGW test harness.
    return !stat(path.c_str(),&s);
#else
    return !lstat(path.c_str(),&s);
#endif
}

bool regular(const string& name,struct stat& s) {
    if (!logName(name)) return false;
    auto slash=name.find('/');
    if (slash!=string::npos && (!metadata(name.substr(0,slash),s) || !S_ISDIR(s.st_mode))) return false;
    return metadata(name,s) && S_ISREG(s.st_mode) && s.st_size>=0;
}

bool listing(const string& prefix,string& result) {
    DIR* dir=opendir((Root+prefix).c_str());
    if (!dir) return false;
    bool ok=true;
    while (auto* entry=readdir(dir)) {
        string leaf=entry->d_name, name=prefix+leaf;
        struct stat s{};
        if (prefix.empty() && component(leaf) && metadata(name,s) && S_ISDIR(s.st_mode)) {
            ok=listing(name+"/",result);
        } else if (regular(name,s)) {
            string line=name+" "+std::to_string(s.st_size)+" "+std::to_string(s.st_mtime)+"\n";
            if (result.size()+line.size()>Block) ok=false;
            else result+=line;
        }
        if (!ok) break;
    }
    closedir(dir);
    return ok;
}

bool number(const string& arg,size_t& value) {
    if (arg.empty() || arg.size()>7) return false;
    value=0;
    for (char ch:arg) {
        if (ch<'0' || ch>'9') return false;
        value=value*10+size_t(ch-'0');
    }
    return value<=Limit;
}
}

std::string readWoLog(const std::string& command) {
    if (command=="wolog list\n") {
        string result="+";
        return listing("",result) ? result : "!log_directory_unavailable";
    }
    bool digest=command.compare(0,11,"wolog hash ")==0;
    if ((!digest && command.compare(0,11,"wolog read ")!=0) || command.size()>260 ||
        command.back()!='\n') return "!invalid_log_request";
    size_t end=command.find(' ',11);
    if (end==string::npos) return "!invalid_log_request";
    const auto name=command.substr(11,end-11);
    auto args=command.substr(end+1,command.size()-end-2);
    size_t off=0,len=0;
    if (!digest) {
        auto sep=args.find(' ');
        if (sep==string::npos || !number(args.substr(0,sep),off)) return "!invalid_offset";
        args.erase(0,sep+1);
    }
    if (!number(args,len) || (!digest && len>Block) || off+len>Limit) return "!invalid_size";
    struct stat s{};
    if (!regular(name,s)) return "!log_missing";
    if (off+len>uint64_t(s.st_size)) return "!log_changed";
    FILE* f=fopen((Root+name).c_str(),"rb");
    if (!f) return "!log_open_failed";
    string out="+";
    bool ok=true;
    if (digest) {
        crypto_hash_sha256_state state{};
        crypto_hash_sha256_init(&state);
        unsigned char buf[4096];
        while (len) {
            size_t n=std::min(len,sizeof(buf));
            if (fread(buf,1,n,f)!=n) {ok=false;break;}
            crypto_hash_sha256_update(&state,buf,n);
            len-=n;
        }
        crypto_hash_sha256_final(&state,buf);
        char hex[65];
        out+=sodium_bin2hex(hex,sizeof(hex),buf,32);
    } else {
        out.resize(1+len);
        ok=fseek(f,long(off),SEEK_SET)==0 && fread(out.data()+1,1,len,f)==len;
    }
    fclose(f);
    return ok ? out : "!log_changed";
}
}
