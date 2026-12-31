#pragma once
#include "relay.hpp"
namespace nxb {
struct Release {
    string version, sha;
    size_t size = 0;
};
bool newer(const string& candidate, const string& current);
bool verifyRelease(const string& manifest, Release& out);
bool verifyImage(const Release& release, const string& bytes);
bool requestedRelease(const Command& request, const Release& release, const string& current);
bool prepareResume(const string& directory, const Remote& remote, const string& id,
                   const string& manifest, uint64_t pid, uint64_t now);
string takeResume(const string& directory, const Remote& remote, const string& version,
                  uint64_t pid, uint64_t now);
void clearResume(const string& directory);
bool install(const string& directory, const Release& release, const string& bytes, string& error);
}
