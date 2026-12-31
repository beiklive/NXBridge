#include "workspace.hpp"
#include <charconv>
#include <sodium.h>
#include <cstdio>
#include <sys/stat.h>
#include <dirent.h>
#include <cerrno>
#include <algorithm>
#ifdef _WIN32
#include <direct.h>
#endif

namespace nxb {
namespace {
constexpr size_t Block=262144, Limit=256u<<20;
bool folder(const string& name) {
    return name=="builds" || name=="data" || name=="results";
}
bool valid(const string& leaf) {
    return !leaf.empty() && leaf.size()<=96 && leaf.front()!='.' && leaf.back()!='.' &&
        leaf.find("..")==string::npos &&
        leaf.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")==string::npos;
}
bool number(const string& token,size_t& n) {
    const auto end=token.data()+token.size();
    auto parsed=std::from_chars(token.data(),end,n);
    return parsed.ec==std::errc{} && parsed.ptr==end && n<=Limit;
}
bool ensure(const string& path) {
#ifdef _WIN32
    if (!_mkdir(path.c_str())) return true;
#else
    if (!mkdir(path.c_str(),0755)) return true;
#endif
    struct stat st{};
    return errno==EEXIST && !stat(path.c_str(),&st) && S_ISDIR(st.st_mode);
}
}
bool artifactName(const string& name) {
    const auto slash=name.find('/');
    return slash!=string::npos && folder(name.substr(0,slash)) && valid(name.substr(slash+1));
}
string fileHash(const string& path) {
    auto* f=fopen(path.c_str(),"rb");
    if (!f) return {};
    crypto_hash_sha256_state h{};
    crypto_hash_sha256_init(&h);
    unsigned char buf[16384];
    size_t n;
    while ((n=fread(buf,1,sizeof(buf),f))) crypto_hash_sha256_update(&h,buf,n);
    bool ok=!ferror(f);
    fclose(f);
    if (!ok) return {};
    crypto_hash_sha256_final(&h,buf);
    char hex[65];
    return sodium_bin2hex(hex,sizeof(hex),buf,32);
}

string workspace(const string& root,const string& packet) {
    const auto split=packet.find('\n');
    if (split==string::npos || split>300 || packet.size()-split-1>Block) return "!bad_header";
    std::vector<string> fields;
    for (size_t i=0;i<=split;) {
        const auto j=std::min(packet.find(' ',i),split);
        if (i==j || fields.size()>=5) return "!bad_header";
        fields.push_back(packet.substr(i,j-i));
        i=j+1;
    }
    if (fields.size()<2) return "!bad_header";
    const auto& op=fields[0];
    const auto& name=fields[1];
    const auto len=packet.size()-split-1;
    if (op!="put" && len) return "!unexpected_data";
    if (op=="ls" && name=="-" && fields.size()==2) return "+builds/\ndata/\nresults/\n";
    const bool listing=op=="ls" && fields.size()==2;
    if (listing ? !folder(name) : !artifactName(name)) return "!invalid_path";
    const string dir=root+"/"+name.substr(0,name.find('/')), path=root+"/"+name;
    if (!ensure(root) || !ensure(dir)) return "!workspace_unavailable";
    struct stat st{};
    if (listing) {
        auto* d=opendir(dir.c_str());
        if (!d) return "!directory";
        string out="+";
        while (auto* e=readdir(d)) {
            const string leaf=e->d_name;
            if (!valid(leaf) || stat((dir+"/"+leaf).c_str(),&st) || !S_ISREG(st.st_mode)) continue;
            out+=leaf+" "+std::to_string(st.st_size)+"\n";
            if (out.size()>Block) {out="!directory_too_large";break;}
        }
        closedir(d);
        return out;
    }
    const bool exists=!stat(path.c_str(),&st);
    if (!exists && errno!=ENOENT) return "!stat";
    if (exists && (!S_ISREG(st.st_mode) || uint64_t(st.st_size)>Limit)) return "!file_type";
    size_t offset=0,total=0;
    if (op=="partial" && fields.size()==3) {
        const auto& sha=fields[2];
        if (sha.size()!=64 || sha.find_first_not_of("0123456789abcdef")!=string::npos)
            return "!invalid_digest";
        if (exists) return "!exists";
        const auto part=dir+"/.upload-"+sha;
        if (stat(part.c_str(),&st)) return errno==ENOENT ? "+0 -" : "!stat";
        if (!S_ISREG(st.st_mode) || uint64_t(st.st_size)>Limit) return "!file_type";
        auto prefix=fileHash(part);
        return prefix.empty() ? "!read" : "+"+std::to_string(st.st_size)+" "+prefix;
    }
    if (op=="put" && fields.size()==5) {
        const auto& sha=fields[4];
        if (!number(fields[2],offset) || !number(fields[3],total) ||
            offset+len>total || (!len && total) || sha.size()!=64 ||
            sha.find_first_not_of("0123456789abcdef")!=string::npos) return "!invalid_block";
        if (exists) return "!exists";
        const auto part=dir+"/.upload-"+sha;
        if (offset && (stat(part.c_str(),&st) || size_t(st.st_size)!=offset)) return "!offset";
        auto* f=fopen(part.c_str(),offset?"ab":"wb");
        if (!f) return "!create";
        bool ok=fwrite(packet.data()+split+1,1,len,f)==len;
        if (fclose(f) || !ok) {remove(part.c_str());return "!write";}
        if (offset+len<total) return "+"+std::to_string(offset+len);
        if (fileHash(part)!=sha) {remove(part.c_str());return "!hash_mismatch";}
        if (rename(part.c_str(),path.c_str())) {remove(part.c_str());return "!rename";}
        return "+"+sha;
    }
    if (!exists) return "!missing";
    const size_t size=st.st_size;
    if (op=="read" && fields.size()==3 && number(fields[2],offset) && offset<=size) {
        string bytes(1+std::min(Block,size-offset),'\0');
        auto* f=fopen(path.c_str(),"rb");
        if (!f) return "!open";
        bool ok=!fseek(f,long(offset),SEEK_SET) && fread(bytes.data()+1,1,bytes.size()-1,f)==bytes.size()-1;
        fclose(f);
        bytes[0]='+';
        return ok ? bytes : "!read";
    }
    if (op=="info" && fields.size()==2) {
        auto sha=fileHash(path);
        return sha.empty() ? "!read" : "+"+std::to_string(size)+" "+sha;
    }
    if (op=="remove" && fields.size()==3 && fields[2].size()==64 && fileHash(path)==fields[2])
        return remove(path.c_str()) ? "!remove" : "+removed";
    return "!rejected";
}
}
