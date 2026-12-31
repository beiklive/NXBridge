#pragma once
#include "report.hpp"
namespace nxb {
string workspace(const string& root, const string& packet);
string fileHash(const string& path);
bool artifactName(const string& name);
}
