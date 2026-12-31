#include <switch.h>
#include <cstdio>
#include "nxbridge.h"

int main() {
    padConfigureInput(8,HidNpadStyleSet_NpadStandard);
    PadState pad{};
    padInitialize(&pad,HidNpadIdType_Handheld);
    if (!nxbStart()) return 1;
    consoleInit(nullptr);
    printf("\x1b[3;5H\x1b[36;1mNXBRIDGE     /     DEVICE LAB                              " NXB_VERSION "\x1b[0m");
    printf("\x1b[5;5H---------------------------------------------------------------------");
    printf("\x1b[8;5H\x1b[1mRestart this Switch?\x1b[0m");
    printf("\x1b[11;5HA restart closes all applications and disconnects this session.");
    printf("\x1b[13;5HUnsaved progress will be lost.");
    printf("\x1b[17;5H\x1b[36;1mHold + and - together on the handheld for 3 seconds.\x1b[0m");
    printf("\x1b[20;5HPress B to cancel and return to NXBridge.");
    nxbLog("waiting for handheld confirmation");
    const auto start=armGetSystemTick();
    const u64 combo=HidNpadButton_Plus|HidNpadButton_Minus;
    bool released=false;
    u64 heldSince=0;
    while (appletMainLoop() && nxbFrame()) {
        padUpdate(&pad);
        const u64 elapsed=armTicksToNs(armGetSystemTick()-start)/1000000;
        const u64 buttons=padGetButtons(&pad);
        if (elapsed>=30000 || (buttons&HidNpadButton_B)) break;
        if (padIsHandheld(&pad) && !(buttons&combo)) released=true;
        if (!padIsHandheld(&pad)) released=false;
        if (!released || buttons!=combo) heldSince=0;
        else if (!heldSince) heldSince=elapsed;
        const u64 held=heldSince ? elapsed-heldSince : 0;
        printf("\x1b[24;5HAuto-cancel in %2u s                         Hold     %3u%%",
               unsigned(30-elapsed/1000),unsigned(held/30));
        consoleUpdate(nullptr);
        if (held>=3000) {
            nxbLog("handheld confirmed restart");
            Result rc=spsmInitialize();
            if (R_SUCCEEDED(rc)) {
                rc=spsmShutdown(true);
                spsmExit();
            }
            if (R_FAILED(rc)) nxbFailure(rc,"system restart failed");
            else nxbLog("system accepted restart");
            consoleExit(nullptr);
            nxbFinish();
            return R_FAILED(rc);
        }
    }
    nxbLog("restart request cancelled");
    consoleExit(nullptr);
    nxbFinish();
    return 0;
}
