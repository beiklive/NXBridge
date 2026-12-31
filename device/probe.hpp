#pragma once
#include "report.hpp"
namespace nxb {
using Refresh = void (*)(const Report&);
void probe(Report& report, Refresh refresh, bool testPad);
void readPower(Report& report, bool recordCalls=false);
string grabJpeg(string& image, Report* report = nullptr);
bool initNetwork();
void exitNetwork();
}
