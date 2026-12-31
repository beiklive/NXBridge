#include <switch.h>
#include <cstdio>
#include "nxbridge.h"

int main() {
    padConfigureInput(8,HidNpadStyleSet_NpadStandard);
    PadState pad{};
    padInitializeAny(&pad);
    if (!nxbStart()) return 1;
    consoleInit(nullptr);
    printf("\x1b[3;5H\x1b[36;1mNXBRIDGE     /     DEVICE LAB                              " NXB_VERSION "\x1b[0m");
    printf("\x1b[5;5H---------------------------------------------------------------------");
    printf("\x1b[8;5H\x1b[1mController check\x1b[0m");
    printf("\x1b[10;5HLIVE    Independent homebrew target    /    HBL");
    printf("\x1b[19;5HLEFT / RIGHT    Move selection");
    printf("\x1b[22;5H---------------------------------------------------------------------");
    printf("\x1b[27;5H+    Return to NXBridge                      Auto-return after 60 s");
    int selection=2;
    const auto start=armGetSystemTick();
    unsigned seconds=0;
    while (appletMainLoop() && nxbFrame()) {
        padUpdate(&pad);
        auto elapsed=armTicksToNs(armGetSystemTick()-start)/1000000;
        const auto buttons=padGetButtonsDown(&pad);
        if ((buttons&HidNpadButton_Plus) || elapsed>=60000) break;
        if (buttons&HidNpadButton_Right) { selection=(selection+1)%5; nxbLog("right"); }
        if (buttons&HidNpadButton_Left) { selection=(selection+4)%5; nxbLog("left"); }
        for (int i=0;i<5;++i)
            printf("\x1b[14;%dH%s    %02d    \x1b[0m",5+i*14,i==selection?"\x1b[46;30m":"\x1b[44;37m",i+1);
        if (elapsed/1000>seconds) {
            ++seconds;
            nxbLog("frame loop active");
        }
        printf("\x1b[24;5HElapsed  %5lu ms                 Selected    %02d",static_cast<unsigned long>(elapsed),selection+1);
        consoleUpdate(nullptr);
    }
    consoleExit(nullptr);
    nxbFinish();
    return 0;
}
