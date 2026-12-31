#pragma once
#include <switch.h>
#include <string>
#include <cmath>

namespace nxb {
class Metrics {
    using Text=std::string;
    u64 last=0, idle=0;
    int core=-1;
    uint32_t frames=0;
    Text cached;
    static Text clockHz(PcvModuleId id) {
        ClkrstSession handle{};
        if (R_FAILED(clkrstOpenSession(&handle,id,3))) return "null";
        u32 hz{};
        Result rc=clkrstGetClockRate(&handle,&hz);
        clkrstCloseSession(&handle);
        return rc || !hz ? "null" : std::to_string(hz);
    }
    static Text temperature(TsDeviceCode sensor) {
        TsSession s{};
        if (R_FAILED(tsOpenSession(&s,sensor))) return "null";
        float value{};
        Result rc=tsSessionGetTemperature(&s,&value);
        tsSessionClose(&s);
        return rc || !std::isfinite(value) ? "null" : std::to_string(int(std::round(value*1000)));
    }
public:
    const Text& read(bool hasFrameCounter=false, uint32_t count=0) {
        using std::to_string;
        u64 now=armGetSystemTick(),ms=armTicksToNs(now-last)/1000000;
        if (last && ms<1000) return cached;
        Text cpu="null",gpu="null",emc="null",soc="null",pcb="null",skin="null",busy="null",fps="null";
        int c=svcGetCurrentProcessorNumber();
        u64 current=0,mem=0,cap=0;
        if (R_SUCCEEDED(svcGetInfo(&current,InfoType_IdleTickCount,INVALID_HANDLE,TickCountInfo_Total))) {
            if (last && core==c && current>=idle && current-idle<=now-last)
                busy=to_string(1000-(current-idle)*1000/(now-last));
            core=c;
            idle=current;
        } else core=-1;
        if (last && hasFrameCounter && ms) fps=to_string(uint64_t(count-frames)*1000000/ms);
        frames=count;
        last=now;
        const auto used=svcGetInfo(&mem,InfoType_UsedMemorySize,CUR_PROCESS_HANDLE,0);
        const auto total=svcGetInfo(&cap,InfoType_TotalMemorySize,CUR_PROCESS_HANDLE,0);
        if (hosversionAtLeast(8,0,0) && R_SUCCEEDED(clkrstInitialize())) {
            cpu=clockHz(PcvModuleId_CpuBus);
            gpu=clockHz(PcvModuleId_GPU);
            emc=clockHz(PcvModuleId_EMC);
            clkrstExit();
        }
        if (hosversionAtLeast(10,0,0) && R_SUCCEEDED(tsInitialize())) {
            soc=temperature(TsDeviceCode_LocationExternal);
            pcb=temperature(TsDeviceCode_LocationInternal);
            tsExit();
        }
        if (hosversionAtLeast(5,0,0) && R_SUCCEEDED(tcInitialize())) {
            s32 temp{};
            if (R_SUCCEEDED(tcGetSkinTemperatureMilliC(&temp))) skin=to_string(temp);
            tcExit();
        }
        cached="{\"sample_ms\":"+to_string(armTicksToNs(now)/1000000)+
            ",\"cpu_hz\":"+cpu+",\"gpu_hz\":"+gpu+",\"emc_hz\":"+emc+
            ",\"core\":"+to_string(c)+",\"core_busy_permille\":"+busy+
            ",\"soc_mc\":"+soc+",\"board_mc\":"+pcb+",\"skin_mc\":"+skin+
            ",\"process_bytes\":"+(used?"null":to_string(mem))+
            ",\"limit_bytes\":"+(total?"null":to_string(cap))+",\"fps_milli\":"+fps+"}";
        return cached;
    }
};
}
