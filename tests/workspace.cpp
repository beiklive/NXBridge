#include "workspace.hpp"
#include <cassert>
#include <cstdio>
#include <sodium.h>
using namespace nxb;
int main(int argc,char** argv) {
    assert(argc==2 && sodium_init()>=0);
    const string dir=argv[1];
    auto req=[&](string cmd,string body=""){return workspace(dir,cmd+"\n"+body);};
    for (auto& s: {"../other","data/../test","results/...","builds/.hidden","data/c:d","sdmc:/root","data/a\\b"})
        assert(req(string("info ")+s)=="!invalid_path");
    string a(262144,'\0'),b("B\xff");
    unsigned char h[32];
    char buf[65];
    crypto_hash_sha256(h,(const unsigned char*)(a+b).data(),a.size()+b.size());
    const string hash=sodium_bin2hex(buf,65,h,32);
    assert(req("put data/item 262144 262146 "+hash,b)=="!offset");
    assert(req("partial data/item "+hash)=="+0 -");
    assert(req("partial data/item ../bad")=="!invalid_digest");
    assert(req("put data/item 0 262146 "+hash,a)=="+262144");
    assert(req("partial data/item "+hash)=="+262144 "+fileHash(dir+"/data/.upload-"+hash));
    assert(req("info data/item")=="!missing");
    assert(req("put data/item 262144 262146 "+hash,"aa")=="!hash_mismatch");
    assert(req("put data/item 0 262146 "+hash,a)=="+262144");
    assert(req("put data/item 262144 262146 "+hash,b)=="+"+hash);
    assert(req("put data/item 0 262146 "+hash,a)=="!exists");
    assert(req("partial data/item "+hash)=="!exists");
    assert(req("ls data").find("item 262146")!=string::npos);
    assert(req("read data/item 0")=="+"+a);
    assert(req("read data/item 262144")=="+"+b);
    assert(req("remove data/item "+string(64,'b'))=="!rejected");
    assert(req("info data/item")=="+262146 "+hash);
    assert(req("remove data/item "+hash)=="+removed");
}
