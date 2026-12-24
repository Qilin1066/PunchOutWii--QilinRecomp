// The file worker (runtime/src/file_worker.cpp): jobs in the order posted, off the posting thread,
// wait() for all of them, a throwing job dropped, wait() from a job not waiting for itself, a timed
// wait giving up on a job still running, and the destructor running what is left.
#include "qilin/rt/file_worker.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
int g_failures = 0;
void expect(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAILED: %s\n", what);
    ++g_failures;
}
}  // namespace

int main() {
    using namespace std::chrono_literals;
    {
        qilin::rt::FileWorker worker;
        std::vector<int> order;  // (touched by the worker's thread only, read after wait)
        std::atomic<bool> elsewhere{true};
        const std::thread::id here = std::this_thread::get_id();
        for (int i = 0; i < 50; ++i)
            worker.post([&order, &elsewhere, here, i] {
                if (std::this_thread::get_id() == here) elsewhere = false;
                order.push_back(i);
            });
        worker.post([] { throw std::runtime_error("a failed write"); });
        worker.post([&order] { order.push_back(50); });
        expect(worker.wait(), "wait() returns true once the jobs ran");
        expect(!worker.busy(), "not busy after wait()");
        expect(elsewhere, "the jobs ran off the posting thread");
        bool in_order = order.size() == 51;
        for (size_t i = 0; in_order && i < order.size(); ++i) in_order = order[i] == int(i);
        expect(in_order, "the jobs ran in the order posted, past a throwing one");

        std::atomic<bool> inner{true};
        worker.post([&worker, &inner] { inner = worker.wait(); });
        expect(worker.wait(), "wait() after a job that waits");
        expect(!inner, "wait() from a job returns false at once (no waiting for itself)");

        std::atomic<bool> release{false};
        worker.post([&release] {
            while (!release) std::this_thread::sleep_for(1ms);
        });
        expect(!worker.wait(20ms), "a timed wait gives up on a job still running");
        expect(worker.busy(), "busy while a job runs");
        release = true;
        expect(worker.wait(), "and returns once it ends");
    }
    {
        std::atomic<int> ran{0};
        {
            qilin::rt::FileWorker worker;
            for (int i = 0; i < 10; ++i)
                worker.post([&ran] {
                    std::this_thread::sleep_for(1ms);
                    ++ran;
                });
        }
        expect(ran == 10, "the destructor runs the jobs left before joining");
    }
    {
        expect(qilin::rt::wait_for_files(0ms), "wait_for_files without the program's worker started");
        std::atomic<bool> done{false};
        qilin::rt::file_worker().post([&done] { done = true; });
        expect(qilin::rt::wait_for_files() && done, "the program's worker, waited for by wait_for_files");
        expect(&qilin::rt::file_worker() == &qilin::rt::file_worker(), "one program-wide worker");
    }
    if (g_failures) return 1;
    std::puts("file worker: all passed");
    return 0;
}
