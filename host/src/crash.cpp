#include "crash.hpp"

#include "guest_memory.hpp"
#include "thread.hpp"

#include <dlfcn.h>
#if defined(__ANDROID__) && __ANDROID_API__ < 33
#include <unwind.h>
#else
#include <execinfo.h>
#endif
#include <signal.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ma::host {

namespace {

void report_frame(void* pc) {
    Dl_info info{};
    if (dladdr(pc, &info) && info.dli_sname) {
        const char* name = info.dli_sname;
        if (std::strncmp(name, "sub_", 4) == 0) {
            std::fprintf(stderr, "    guest %s\n", name);
        } else {
            std::fprintf(stderr, "    host  %s\n", name);
        }
    } else {
        std::fprintf(stderr, "    ?     %p\n", pc);
    }
}

void on_fault(int sig, siginfo_t* info, void*) {
    auto fault = reinterpret_cast<uintptr_t>(info->si_addr);
    auto base = reinterpret_cast<uintptr_t>(ma_guest_base);
    std::fprintf(stderr, "\n[CRASH] signal %d", sig);
    if (base != 0 && fault >= base && fault < base + kGuestSpan) {
        std::fprintf(stderr, " at guest address 0x%08x", static_cast<uint32_t>(fault - base));
    } else {
        std::fprintf(stderr, " at host address %p", info->si_addr);
    }
    if (auto* t = current_thread()) {
        std::fprintf(stderr, " (thread %u, eip~0x%08x, esp=0x%08x, eax=0x%08x, ecx=0x%08x)", t->id, eip(t->state),
                     esp(t->state), eax(t->state), ecx(t->state));
    }
    std::fprintf(stderr, "\n");
    // TEMP DIAGNOSTIC (model bbox crash at 0x00534120): identify the model
    // whose CBaseModelInfo has a null bbox pointer (+0x14). 0x534120 reads a
    // 16-bit model ID from [ecx+0x22] (thiscall), looks up
    // ms_modelInfoPtrs[model] at 0x00a9b0c8, then dereferences info+0x14.
    if (auto* t = current_thread()) {
        uint32_t pc = eip(t->state);
        if (pc >= 0x00534120 && pc < 0x00534200) {
            uint32_t this_ptr = ecx(t->state);
            int32_t model_id = -1;
            uint32_t info = 0, bbox = 0;
            if (this_ptr >= 0x02000000 && this_ptr < 0x70000000) {
                model_id = mem::read<int16_t>(this_ptr + 0x22);
                if (model_id >= 0 && model_id < 30000) {
                    info = mem::read<uint32_t>(0x00a9b0c8 + static_cast<uint32_t>(model_id) * 4);
                    if (info != 0 && info >= 0x00400000 && info < 0x70000000) {
                        bbox = mem::read<uint32_t>(info + 0x14);
                    }
                }
            }
            std::fprintf(stderr, "[CRASH] model_diag: this=0x%08x model=%d info=0x%08x bbox=0x%08x\n", this_ptr,
                         model_id, info, bbox);
        }
    }
    print_host_backtrace();
    std::fflush(stderr);
    std::_Exit(128 + sig);
}

}

void print_host_backtrace() {
    void* frames[64];
#if defined(__ANDROID__) && __ANDROID_API__ < 33
    // bionic's backtrace() needs API 33; the unwinder works on every level.
    struct Walk {
        void** frames;
        int n;
    } walk{frames, 0};
    _Unwind_Backtrace(
        [](_Unwind_Context* ctx, void* arg) {
            auto* w = static_cast<Walk*>(arg);
            if (uintptr_t pc = _Unwind_GetIP(ctx); pc != 0 && w->n < 64) {
                w->frames[w->n++] = reinterpret_cast<void*>(pc);
            }
            return w->n < 64 ? _URC_NO_REASON : _URC_END_OF_STACK;
        },
        &walk);
    int n = walk.n;
#else
    int n = backtrace(frames, 64);
#endif
    std::fprintf(stderr, "  backtrace (innermost first):\n");
    for (int i = 0; i < n; ++i) {
        report_frame(frames[i]);
    }
}

void install_crash_handler() {
    static char alt_stack[1 << 16];
    stack_t ss{};
    ss.ss_sp = alt_stack;
    ss.ss_size = sizeof alt_stack;
    sigaltstack(&ss, nullptr);
    struct sigaction sa{};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
    sigaction(SIGFPE, &sa, nullptr);
}

}
