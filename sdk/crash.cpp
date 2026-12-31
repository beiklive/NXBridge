// Optional libnx exception hook. Applications with an existing exception handler
// should omit this object.
#include <switch.h>
#include <cstdio>
#include <atomic>
namespace {
struct Record {
    char magic[8];
    uint32_t reason,esr;
    uint64_t pc,lr,sp,far;
};
static_assert(sizeof(Record)==48);
std::atomic<bool> armed{false};
FsFileSystem sd{};
FsFile output{};
char path[FS_MAX_PATH];
}
extern "C" {
alignas(16) unsigned char __nx_exception_stack[32768];
u64 __nx_exception_stack_size=sizeof(__nx_exception_stack);
bool nxbOpenException(const char* id) {
    snprintf(path,sizeof(path),"/switch/NXBridge/work/results/%s.crash",id);
    if (R_FAILED(fsOpenSdCardFileSystem(&sd))) return false;
    if (R_FAILED(fsFsCreateFile(&sd,path,sizeof(Record),0))) {
        fsFsClose(&sd);
        return false;
    }
    if (R_FAILED(fsFsOpenFile(&sd,path,FsOpenMode_Write,&output))) {
        fsFsDeleteFile(&sd,path);
        fsFsClose(&sd);
        return false;
    }
    armed.store(true);
    return true;
}
void nxbCloseException() {
    if (!armed.exchange(false)) return;
    fsFileClose(&output);
    fsFsDeleteFile(&sd,path);
    fsFsClose(&sd);
}
void nxbWriteException(const ThreadExceptionDump* ctx) {
    if (!armed.exchange(false) || !ctx) return;
    const Record record{"NXB-EX1",ctx->error_desc,ctx->esr,ctx->pc.x,ctx->lr.x,ctx->sp.x,ctx->far.x};
    fsFileWrite(&output,0,&record,sizeof(record),FsWriteOption_Flush);
}
void __libnx_exception_handler(ThreadExceptionDump* ctx) {
    nxbWriteException(ctx);
    svcExitProcess();
}
}
