// The crash handler writes a report (report.hpp), run by CTest once for each
// kind and judged by what it prints: a bad access on a named host thread, on Windows one in a
// library of the system's too (each with the module it is in), and
// a stack overflow, which needs the handler's own stack (prepare_crash_stack), an abort(), and a
// C++ exception nothing catches, which must be named with what it says; and one for want of
// memory, which must say so, and only after asking for a while.
// And the log file's size: it stops taking lines at 64 MiB, but a crash's report is still written.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

#include "qilin/rt/file.hpp"
#include "qilin/rt/file_worker.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/system.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
volatile bool g_stop = false;
volatile int g_sum = 0;
volatile int* volatile g_nowhere = nullptr;

#if defined(_MSC_VER)
__declspec(noinline)
#else
[[gnu::noinline]]
#endif
int deeper(int n) {
    volatile char frame[512];
    frame[0] = static_cast<char>(n);
    if (g_stop) return n;
    const int below = deeper(n + 1);  // (not a tail call: the frame is used after it)
    g_sum = g_sum + frame[0];
    return below + frame[0];
}
}  // namespace

int main(int argc, char** argv) {
    namespace rt = qilin::rt;
    if (argc != 2) {
        std::fprintf(stderr, "usage: qilin_crash_report_test overflow|fault|library|abort|exception|memory|both|log\n");
        return 2;
    }
    if (std::strcmp(argv[1], "log") == 0) {
        // Named for this run: the sister projects' tests, run at once, wrote one file of that name.
        const std::filesystem::path path =
            std::filesystem::temp_directory_path() / ("qilin_log_size_test-" + std::to_string(std::random_device{}()) + ".log");
        std::FILE* log = rt::open_file(path, "wb");
        if (!log) return std::printf("FAIL the log can't be made\n"), 1;
        std::fflush(stderr);
#if defined(_WIN32)
        const char* nowhere = "NUL";
#else
        const char* nowhere = "/dev/null";
#endif
        // The console gets the lines too, 70 MiB of them: it goes nowhere.
        if (!std::freopen(nowhere, "w", stderr)) {
            std::fclose(log);
            return std::printf("FAIL stderr can't be sent nowhere\n"), 1;
        }
        rt::set_log_file(log);
        const std::string line(64 << 10, 'x');
        for (int i = 0; i < 1120; ++i) rt::log("%s", line.c_str());  // 70 MiB
        rt::report_crash("the test's last words");
        rt::set_log_file(nullptr);
        std::fclose(log);
        std::string text;
        {
            std::ifstream in(path, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), {});
        }
        std::error_code ec;
        std::filesystem::remove(path, ec);
        const size_t full = text.find("the log has reached 64 MiB");
        const bool ok = text.size() <= (size_t{64} << 20) + 4096 && full != std::string::npos &&
                        text.find("the log has reached", full + 1) == std::string::npos &&
                        text.find("crashed: the test's last words", full) != std::string::npos;
        std::printf("%s the log stops at 64 MiB, said once, and a crash after it is still written (%zu bytes)\n", ok ? "ok" : "FAIL", text.size());
        return ok ? 0 : 1;
    }
    rt::install_crash_handler();
    rt::set_build("the test's build 1.2.3");  // (named in the report, the platform after it)
    const bool overflow = std::strcmp(argv[1], "overflow") == 0, aborting = std::strcmp(argv[1], "abort") == 0,
               throwing = std::strcmp(argv[1], "exception") == 0, memory = std::strcmp(argv[1], "memory") == 0,
               library = std::strcmp(argv[1], "library") == 0;
    if (memory) {
        // What `new` does when the system refuses: it calls the handler until that gives up. Some
        // memory in time is a request met; none for two seconds is bad_alloc, then at once.
        const std::new_handler refused = std::get_new_handler();
        const auto gave_up = [&](int calls) {
            try {
                for (int i = 0; i < calls; ++i) refused();
            } catch (const std::bad_alloc&) {
                return true;
            }
            return false;
        };
        const auto ms_since = [](std::chrono::steady_clock::time_point t) {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t).count();
        };
        if (!refused) return std::printf("FAIL no handler for memory refused\n"), 1;
        if (gave_up(3)) return std::printf("FAIL it gave up at once\n"), 1;
        const auto t0 = std::chrono::steady_clock::now();
        if (!gave_up(1000) || ms_since(t0) < 1000) return std::printf("FAIL it didn't ask for two seconds, then give up\n"), 1;
        const auto t1 = std::chrono::steady_clock::now();
        if (!gave_up(1) || ms_since(t1) > 1000) return std::printf("FAIL it waited again just after\n"), 1;
    }
    if (std::strcmp(argv[1], "saving") == 0)  // a save on another thread, then the crash below
        rt::file_worker().post([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            std::fputs("the save is written\n", stderr);
            std::fflush(stderr);
        });
    if (std::strcmp(argv[1], "both") == 0) {  // two threads at once: one report, whole, and the end
        std::thread other([] { *g_nowhere = 1; });
        std::thread([] { *g_nowhere = 2; }).join();
        other.join();
        return 1;
    }
    std::thread([overflow, aborting, throwing, memory, library] {
        rt::set_thread_role("the test's thread");
        rt::prepare_crash_stack();
        if (overflow) g_sum = deeper(0);
        else if (aborting) std::abort();
        else if (memory) throw std::bad_alloc();
        else if (throwing) throw std::runtime_error("what the test throws");
#if defined(_WIN32)
        else if (library) {  // the system's own code reads through null
            using Compare = SIZE_T(NTAPI*)(const void*, const void*, SIZE_T);
            const auto compare = reinterpret_cast<Compare>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlCompareMemory")));
            const int here = 0;
            if (compare) g_sum = static_cast<int>(compare(const_cast<const int*>(g_nowhere), &here, sizeof here));
        }
#else
        else if (library) return;
#endif
        else *g_nowhere = 1;
    }).join();
    std::printf("FAIL the fault was not taken\n");
    return 1;
}
