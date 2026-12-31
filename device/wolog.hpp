#pragma once
#include <string>
namespace nxb {
inline bool isLogRequest(const std::string& command) {
    return command.compare(0,6,"wolog ")==0;
}
std::string readWoLog(const std::string& command);
}
