// Crash logger: on a fatal exception, write code, faulting module+offset, registers and a
// module-relative stack trace to sdmod\sdmod.log (offsets in sdhdship.exe are GOG RVAs that
// scripts/dis.py / gogx.py can disassemble directly).
#include "log.hh"
#include "content.hh"
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <atomic>
#include <cstring>
#pragma comment(lib, "psapi.lib")

namespace sdmod
{
    static void Describe(DWORD64 addr, char* out, size_t n)
    {
        HMODULE mod = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(addr), &mod) && mod) {
            char name[MAX_PATH];
            GetModuleBaseNameA(GetCurrentProcess(), mod, name, MAX_PATH);
            sprintf_s(out, n, "%s+%llX", name, (unsigned long long)(addr - reinterpret_cast<DWORD64>(mod)));
        } else {
            sprintf_s(out, n, "%016llX", (unsigned long long)addr);
        }
    }

    template <typename T>
    static bool ReadCrashMemory(DWORD64 at, T& data)
    {
        SIZE_T read = 0;
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(at),
            &data, sizeof(data), &read) && read == sizeof(data);
    }

    static void DescribePhysicsFrame(const CONTEXT& ctx, DWORD64 image)
    {
        if (ctx.Rip == image + 0xA1BA0) {
            float endpoints[8]{};
            unsigned filter = 0;
            if (ReadCrashMemory(ctx.Rbx, endpoints) && ReadCrashMemory(ctx.Rbx + 0x24, filter))
                Log("  physics ray from %.3f %.3f %.3f to %.3f %.3f %.3f, filter %08X",
                    endpoints[0], endpoints[1], endpoints[2], endpoints[4], endpoints[5], endpoints[6], filter);
        } else if (ctx.Rip == image + 0x59275E) {
            DWORD64 owner = 0, mesh = 0, shape = 0, properties = 0;
            unsigned name = 0, flags = 0, model = 0;
            if (ReadCrashMemory(ctx.Rbx + 0x28, owner) && owner)
                ReadCrashMemory(owner + 0x48, name);
            if (ReadCrashMemory(ctx.Rbx + 0xA0, mesh) && mesh) {
                ReadCrashMemory(mesh + 0xD0, shape);
                ReadCrashMemory(mesh + 0xF0, properties);
                ReadCrashMemory(mesh + 0xE8, model);
            }
            ReadCrashMemory(ctx.Rbx + 0x108, flags);
            Log("  collision owner %08X flags %08X mesh %016llX model %08X shape %016llX properties %016llX",
                name, flags, mesh, model, shape, properties);
        } else if (ctx.Rip == image + 0x131CC12 || ctx.Rip == image + 0xD30A69) {
            const auto shape = ctx.Rip == image + 0x131CC12 ? ctx.R15 : ctx.Rsi;
            Log("  collision query shape %016llX virtual table value %016llX", shape, ctx.Rax);
        }
    }

    static void Walk(CONTEXT ctx)
    {
        const auto image = reinterpret_cast<DWORD64>(GetModuleHandleA(nullptr));
        const bool physics = ctx.Rip == image + 0x131CC12 || ctx.Rip == image + 0xD30A69 ||
            ctx.Rip == image + 0x16E0BF;
        for (int i = 0; i < 40 && ctx.Rip; ++i) {
            char where[MAX_PATH + 32];
            Describe(ctx.Rip, where, sizeof(where));
            Log("  #%02d %s", i, where);
            if (physics) DescribePhysicsFrame(ctx, image);
            DWORD64 base = 0;
            auto fn = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr);
            if (!fn) {
                // leaf function: return address is at [rsp]
                ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp);
                ctx.Rsp += 8;
                continue;
            }
            void* handler_data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &handler_data, &frame, nullptr);
        }
    }

    static std::atomic<bool> gIncheonReturningToMenu;

    void GuardIncheonMenuTeardown(bool enabled)
    {
        gIncheonReturningToMenu.store(enabled, std::memory_order_relaxed);
    }

    static LONG WINAPI OnException(EXCEPTION_POINTERS* e)
    {
        const auto* record = e->ExceptionRecord;
        auto* context = e->ContextRecord;
        DWORD code = record->ExceptionCode;
        if (code == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2 &&
            record->ExceptionInformation[0] == 0 && record->ExceptionInformation[1] == 0xD4 &&
            context->Rax == 0 && gIncheonReturningToMenu.load(std::memory_order_relaxed)) {
            const auto image = reinterpret_cast<DWORD64>(GetModuleHandleA(nullptr));
            const unsigned char compareAndBranch[] = {0x83, 0xB8, 0xD4, 0, 0, 0, 1, 0x75, 0x71};
            if (context->Rip == image + 0xB001F && std::memcmp(reinterpret_cast<const void*>(context->Rip),
                compareAndBranch, sizeof(compareAndBranch)) == 0) {
                // The model was already detached. Resume at the native path that skips
                // reinitializing its animation data, keeping the earlier cleanup intact.
                context->Rip = image + 0xB0099;
                Log("incheon: guarded a detached animation model during menu teardown");
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
        if (code == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2 &&
            record->ExceptionInformation[0] == 0 && record->ExceptionInformation[1] == 0xC8 &&
            context->Rcx == 0 && IncheonSessionActive()) {
            const auto image = reinterpret_cast<DWORD64>(GetModuleHandleA(nullptr));
            const unsigned char compareAndBranch[] = {0x4C, 0x39, 0xB1, 0xC8, 0, 0, 0, 0x0F, 0x84, 0x8A, 2, 0, 0};
            if (context->Rip == image + 0x3E276 && std::memcmp(reinterpret_cast<const void*>(context->Rip),
                compareAndBranch, sizeof(compareAndBranch)) == 0) {
                // Use the render pass's existing skip path for a model whose
                // streaming resource has already been cleared.
                context->Rip = image + 0x3E50D;
                static volatile LONG logged;
                if (InterlockedExchange(&logged, 1) == 0)
                    Log("incheon: skipped a detached scenery resource during rendering");
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
        if (code == EXCEPTION_ACCESS_VIOLATION && IncheonSessionActive()) {
            const auto image = reinterpret_cast<DWORD64>(GetModuleHandleA(nullptr));
            const auto tableRva = context->Rax - image;
            const unsigned char rayCall[] = {0xFF, 0x50, 0x28};
            if (context->Rip == image + 0xD66433 && (tableRva < 0x162B000 || tableRva >= 0x2021000) &&
                std::memcmp(reinterpret_cast<const void*>(context->Rip), rayCall, sizeof(rayCall)) == 0) {
                // The current ray candidate lost its shape table. Advance to the
                // next candidate without touching the closest hit already recorded.
                context->Rip = image + 0xD66444;
                static volatile LONG logged;
                if (InterlockedExchange(&logged, 1) == 0)
                    Log("incheon: skipped a detached shape in a phantom ray");
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
        bool fatal = code == EXCEPTION_ACCESS_VIOLATION || code == 0xC0000374 /* heap corruption */ ||
                     code == EXCEPTION_ILLEGAL_INSTRUCTION || code == EXCEPTION_STACK_OVERFLOW || code == 0xC0000409;
        if (!fatal) return EXCEPTION_CONTINUE_SEARCH;
        static volatile LONG once;
        if (InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
        char where[MAX_PATH + 32];
        Describe(reinterpret_cast<DWORD64>(e->ExceptionRecord->ExceptionAddress), where, sizeof(where));
        auto* c = e->ContextRecord;
        Log("CRASH (first-chance) %08lX at %s (thread %lu)", code, where, GetCurrentThreadId());
        if (code == EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->NumberParameters >= 2)
            Log("  %s address %016llX", e->ExceptionRecord->ExceptionInformation[0] ? "write" : "read", (unsigned long long)e->ExceptionRecord->ExceptionInformation[1]);
        Log("  rax %016llX rbx %016llX rcx %016llX rdx %016llX", c->Rax, c->Rbx, c->Rcx, c->Rdx);
        Log("  rsi %016llX rdi %016llX r8  %016llX r9  %016llX", c->Rsi, c->Rdi, c->R8, c->R9);
        Log("  rsp %016llX rbp %016llX", c->Rsp, c->Rbp);
        Walk(*c);
        // also the raw return addresses into sdhdship.exe found on the stack (helps after unwinds fail)
        auto exe = reinterpret_cast<DWORD64>(GetModuleHandleA(nullptr));
        auto sp = reinterpret_cast<DWORD64*>(c->Rsp);
        int shown = 0;
        for (int i = 0; i < 2048 && shown < 24; ++i) {
            DWORD64 v;
            __try { v = sp[i]; } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
            if (v > exe + 0x1000 && v < exe + 0x162B000) { Log("  stack+%04X sdhdship.exe+%llX", i * 8, (unsigned long long)(v - exe)); ++shown; }
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    void InstallCrashLogger()
    {
        AddVectoredExceptionHandler(1, &OnException);
    }
}

#include "config.hh"
namespace sdmod
{
    Config gConfig;
    void LoadConfig()
    {
        char full[MAX_PATH];
        GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, full, nullptr);
        auto b = [&](const char* k, bool& v) { v = GetPrivateProfileIntA("debug", k, v ? 1 : 0, full) != 0; };
        b("mount", gConfig.mount); b("preload", gConfig.preload); b("xml", gConfig.xml);
        b("weapons", gConfig.weapons); b("items", gConfig.items); b("profiles", gConfig.profiles);
        b("icons", gConfig.icons); b("strings", gConfig.strings); b("spawn", gConfig.spawn);
        Log("config: mount %d preload %d xml %d weapons %d items %d profiles %d icons %d strings %d spawn %d",
            gConfig.mount, gConfig.preload, gConfig.xml, gConfig.weapons, gConfig.items, gConfig.profiles, gConfig.icons, gConfig.strings, gConfig.spawn);
    }
}

// Engine diagnostics: the shipping build compiles its printf-style debug output to an empty stub
// (GOG 0x2110: spill args, return 0; 461 callers, e.g. the PropertySet XML parser's warnings).
// Hooking it routes those messages into sdmod.log. The stub may be shared by folded no-op
// functions, so only calls whose first argument is a printable string in .rdata are formatted,
// formatting is guarded, and output is capped.
#include "game.hh"
#include "../third_party/minhook/MinHook.h"
#include <stdarg.h>
namespace sdmod
{
    static void* gPrintOrig;
    static volatile LONG gPrintLines;
    static bool InRdata(const char* p)
    {
        auto base = Base();
        auto a = reinterpret_cast<uintptr_t>(p);
        return a >= base + 0x162B000 && a < base + 0x2021000; // .rdata (GOG and Steam both start here)
    }
    static int __cdecl HookPrint(const char* fmt, ...)
    {
        if (!InRdata(fmt) || gPrintLines > 3000) return 0;
        char buf[1024];
        bool ok = true;
        va_list a;
        va_start(a, fmt);
        __try { vsnprintf(buf, sizeof(buf), fmt, a); } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        va_end(a);
        if (!ok) return 0;
        size_t n = strlen(buf);
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
        for (size_t i = 0; i < n; ++i) if (static_cast<unsigned char>(buf[i]) < 32) buf[i] = ' ';
        if (!n) return 0;
        InterlockedIncrement(&gPrintLines);
        Log("engine: %s", buf);
        return 0;
    }
    void InstallEngineLog()
    {
        char full[MAX_PATH];
        GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, full, nullptr);
        if (!GetPrivateProfileIntA("debug", "engine_log", 1, full)) return;
        Func f = { "engine debug printf stub", 0, 0x2110, "48 89 54 24 10 4C 89 44 24 18 33 C0 4C 89 4C 24 20 C3" };
        void* p = Resolve(f);
        if (p && MH_CreateHook(p, reinterpret_cast<void*>(&HookPrint), &gPrintOrig) == MH_OK && MH_EnableHook(p) == MH_OK)
            Log("engine debug output -> sdmod.log (sdmod.ini [debug] engine_log=0 to disable)");
    }
}
