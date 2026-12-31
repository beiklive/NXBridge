#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
// Call on the application's main thread, once at startup, once per frame,
// and once after releasing all application graphics and other resources.
bool nxbStart(void);
bool nxbFrame(void);
void nxbLog(const char* message);
void nxbFailure(unsigned code, const char* message);
void nxbFinish(void);
#ifdef __cplusplus
}
#endif
