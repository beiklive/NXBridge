#include "relay.hpp"
#include "wolog.hpp"
#include "lan.hpp"
#include <curl/curl.h>
#include <cstdio>
#include <cstdlib>
#include <charconv>
#include <cstring>

namespace nxb {
namespace {
bool hex(const string& s, size_t len) {
    return s.size() == len && s.find_first_not_of("0123456789abcdef") == string::npos;
}

struct Reply { string body; size_t limit; };
size_t sendChunk(char* dest,size_t size,size_t count,void* user) {
    auto& data=*static_cast<std::string_view*>(user);
    size_t n=std::min(data.size(),std::min(size*count,size_t(8192)));
    if (n) std::memcpy(dest,data.data(),n);
    data.remove_prefix(n);
    return n;
}
size_t receive(char* data, size_t size, size_t count, void* user) {
    auto& reply = *static_cast<Reply*>(user);
    size_t n = size * count;
    if (n > reply.limit - reply.body.size()) return 0;
    reply.body.append(data, n);
    return n;
}
}

// Wire identifiers must be lowercase, unlike the console's hexadecimal Result codes.
string sessionId(uint64_t value) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(value));
    return buf;
}

void Remote::disconnect() const {
    if (connection) curl_easy_cleanup(connection);
    connection = nullptr;
#ifdef __SWITCH__
    if (endpoint) {
        endpoint->closeAll();
        delete endpoint;
        endpoint=nullptr;
    }
#endif
}

#ifdef __SWITCH__
bool Remote::setLan(bool enabled) {
    if (enabled==lan) return true;
    if (enabled) {
        if (caFile.empty() || secret.empty()) return false;
        auto* f=fopen(LanMarker,"wb");
        if (!f) return false;
        fclose(f);
    } else if (remove(LanMarker) && errno!=ENOENT) return false;
    disconnect();
    lan=enabled;
    return true;
}
#endif

bool Remote::read(const string& path) {
    disconnect();
    origin.clear();
    secret.clear();
    caFile.clear();
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[256];
    size_t n = fread(buf, 1, sizeof(buf), f);
    bool valid = !ferror(f) && n < sizeof(buf);
    fclose(f);
    if (!valid) return false;
    string text(buf, n);
    auto line = [&]() {
        size_t end = text.find('\n');
        string s = text.substr(0, end);
        text.erase(0, end == string::npos ? end : end + 1);
        if (!s.empty() && s.back() == '\r') s.pop_back();
        return s;
    };
    string url = line(), token = line();
    bool customCA = !text.empty();
    if (customCA && line() != "ca=bridge-ca.pem") return false;
    if (url.compare(0, 8, "https://") || !hex(token, 64) || !text.empty()) return false;
    string host = url.substr(8);
    if (host.empty() || host.size() > 48 ||
        host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:") != string::npos)
        return false;
    size_t colon = host.find(':');
    if (colon != string::npos) {
        auto port = host.substr(colon + 1);
        if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != string::npos ||
            std::atoi(port.c_str()) < 1 || std::atoi(port.c_str()) > 65535) return false;
        host.resize(colon);
    }
    if (host.empty() || host.front() == '.' || host.back() == '.' || host.find("..") != string::npos)
        return false;
    if (customCA) caFile = path.substr(0, path.find_last_of("/\\") + 1) + "bridge-ca.pem";
    origin = url;
    secret = token;
#ifdef __SWITCH__
    lan=useLan();
#endif
    return true;
}

string Remote::transfer(const string& endpoint, const string& session, const string& ack,
                        const string& result, std::string_view body, size_t limit, string& error,
                        const string& observed) const {
    error.clear();
    if (!hex(session, 16) || !(ack == "-" || hex(ack, 16))) {
        error = "会话编号异常";
        return {};
    }
    if (!hex(secret, 64) || origin.empty()) {
        error = "配置异常";
        return {};
    }
    if (!connection) connection = curl_easy_init();
    CURL* h = connection;
    if (!h) {
        error = "curl init";
        return {};
    }
    curl_slist* headers = nullptr;
    auto header = [&](const string& s) {
        auto* next = curl_slist_append(headers, s.c_str());
        if (!next) return false;
        headers = next;
        return true;
    };
    string url = origin + "/v1/" + endpoint;
    string bearer=secret;
#ifdef __SWITCH__
    if (lan) {
        // Numeric TLS identity: no DNS and no public connection in LAN mode.
        url="https://127.0.0.1:19444/v1/"+endpoint;
        bearer=lanToken(secret);
        if (!this->endpoint) this->endpoint=new LanEndpoint;
        if (caFile.empty() ||
            curl_easy_setopt(h,CURLOPT_PROXY,"")!=CURLE_OK ||
            curl_easy_setopt(h,CURLOPT_OPENSOCKETFUNCTION,lanOpen)!=CURLE_OK ||
            curl_easy_setopt(h,CURLOPT_OPENSOCKETDATA,this)!=CURLE_OK ||
            curl_easy_setopt(h,CURLOPT_SOCKOPTFUNCTION,lanConnected)!=CURLE_OK) {
            error="lan_config";
            return {};
        }
    }
#endif
    Reply response{{},limit};
    bool upload = endpoint == "frame" || endpoint == "receipt";
    bool download = endpoint == "update/nro";
    long status = 0;
    CURLcode rc = CURLE_OUT_OF_MEMORY;
    if (!caFile.empty() && curl_easy_setopt(h, CURLOPT_CAINFO, caFile.c_str()) != CURLE_OK) {
        error = "CA 配置失败";
    } else if (header(endpoint=="receipt" ? "Content-Type: application/octet-stream" :
                      upload ? "Content-Type: image/jpeg" : "Content-Type: application/json") &&
        header("Expect:") && header("X-NXB-Protocol: 2") && header("X-NXB-Result: " + result) && header("Authorization: Bearer " + bearer) &&
        (!waitForWork || endpoint!="poll" || result=="stopped" || header("X-NXB-Wait: 1")) &&
        (!nativeSteps || endpoint!="poll" || header("X-NXB-Step: 1")) &&
        (observed.empty() || (upload && observed.size()<=256 &&
            observed.find_first_of("\r\n")==string::npos && header("X-NXB-Observed: "+observed))) &&
        header("X-NXB-Session: " + session) && header("X-NXB-Ack: " + ack) &&
        curl_easy_setopt(h, CURLOPT_URL, url.c_str()) == CURLE_OK &&
        curl_easy_setopt(h, CURLOPT_MAXCONNECTS, 1L) == CURLE_OK &&
        curl_easy_setopt(h, CURLOPT_HTTPHEADER, headers) == CURLE_OK &&
        (body.empty() || (curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, long(body.size())) == CURLE_OK &&
            (upload ? (curl_easy_setopt(h,CURLOPT_POST,1L)==CURLE_OK &&
                       curl_easy_setopt(h,CURLOPT_READFUNCTION,sendChunk)==CURLE_OK &&
                       curl_easy_setopt(h,CURLOPT_READDATA,&body)==CURLE_OK)
                    : curl_easy_setopt(h, CURLOPT_POSTFIELDS, body.data()) == CURLE_OK))) &&
        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L) == CURLE_OK &&
        curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1L) == CURLE_OK &&
        curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 2L) == CURLE_OK &&
        curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, 3000L) == CURLE_OK &&
        curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, download ? 45000L : upload ? 9000L : result=="stopped" ? 1100L : 5500L) == CURLE_OK &&
        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L) == CURLE_OK &&
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, receive) == CURLE_OK &&
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &response) == CURLE_OK) {
        rc = curl_easy_perform(h);
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
    }
    // Drop all pointers into this request but retain the live TLS connection.
    curl_easy_reset(h);
    if (rc != CURLE_OK) {
        curl_easy_cleanup(connection);
        connection=nullptr;
    }
    curl_slist_free_all(headers);
    if (!error.empty()) return {};
    if (rc != CURLE_OK) error = "curl " + std::to_string(int(rc));
    else if (status != 200) error = "HTTP " + std::to_string(status);
    return error.empty() ? std::move(response.body) : string{};
}

bool parseCommand(const string& response, Command& out) {
    out = {};
    if (response == "idle") return true;
    if (response == "waited") { out.waited = true; return true; }
    auto sep = response.find(' ');
    if (sep == string::npos) return false;
    out.name = response.substr(0, sep);
    out.id = response.substr(sep+1, 16);
    if (!hex(out.id,16)) return false;
    if (out.name=="work") {
        if (response.size()<=sep+18 || response[sep+17]!=' ' || response.size()>263200) return false;
        out.work=response.substr(sep+18);
        return true;
    }
    if (out.name == "probe" || out.name == "screenshot") return response.size() == sep+17;
    if (out.name == "upgrade") {
        if (response.size()<=sep+18 || response[sep+17]!=' ') return false;
        const auto split=response.find(' ',sep+18);
        if (split==string::npos) return false;
        out.version=response.substr(sep+18,split-(sep+18));
        out.sha=response.substr(split+1);
        if (!hex(out.sha,64) || out.version.size()>=16) return false;
        size_t start=0;
        for (int i=0; i<3; ++i) {
            const auto dot=out.version.find('.',start);
            if ((dot==string::npos)!=(i==2)) return false;
            auto part=out.version.substr(start,dot-start);
            if (part.empty() || part.size()>5 || (part.size()>1 && part[0]=='0') ||
                part.find_first_not_of("0123456789")!=string::npos) return false;
            start=dot+1;
        }
        return true;
    }
    const char* p = response.data()+sep+17;
    const char* end = response.data()+response.size();
    auto number = [&](int& field) {
        if (p == end || *p++ != ' ') return false;
        auto value = std::from_chars(p,end,field);
        if (value.ec != std::errc{}) return false;
        p = value.ptr;
        return true;
    };
    auto input = [&](Input& v) {
        for (int* field : {&v.buttons, &v.lx, &v.ly, &v.rx, &v.ry, &v.ms})
            if (!number(*field)) return false;
        for (int axis : {v.lx,v.ly,v.rx,v.ry}) if (axis < -32767 || axis > 32767) return false;
        return !(v.buttons & ~0xffff) && (v.buttons || v.lx || v.ly || v.rx || v.ry)
               && v.ms>=40 && v.ms<=1500;
    };
    if (out.name=="input") return input(out.pad) && p==end;
    int preview{};
    if (out.name!="step" || !number(preview) || !number(out.settle) || !number(out.gap) ||
        !number(out.count) || preview<0 || preview>1 || out.settle<0 || out.settle>1500 ||
        out.count<0 || out.count>int(out.sequence.size()) || (!out.count && out.settle) ||
        (out.count<2 ? out.gap!=0 : out.gap<40 || out.gap>500)) return false;
    out.preview = preview!=0;
    int total=out.settle;
    for (int i=0; i<out.count; ++i) {
        if (!input(out.sequence[i])) return false;
        total+=out.sequence[i].ms+(i ? out.gap : 0);
    }
    return total<=4500 && p==end;
}

Command Remote::poll(const string& session, const string& ack, const string& json, string& error,
                     const string& result) const {
#ifdef __SWITCH__
    string report=json;
    if (report.size()>1 && report.back()=='}') {
        report.pop_back();
        report+=lan ? ",\"transport\":\"lan\"}" : ",\"transport\":\"cloud\"}";
    }
#else
    const auto& report=json;
#endif
    auto response = transfer("poll", session, ack, result, report, workspace ? 263200 : 384, error);
    if (!error.empty()) return {};
    Command cmd;
    if (!parseCommand(response,cmd) || (cmd.name=="step" && !nativeSteps) ||
        (cmd.name=="work" && !workspace &&
         !(systemKeys && (cmd.work=="home\n" || cmd.work=="capture\n" || isLogRequest(cmd.work)))) ||
        (cmd.name=="upgrade" && !signedUpdate)) {
        error = "响应异常";
        return {};
    }
    if (cmd.id == ack) return {};
    return cmd;
}
}
