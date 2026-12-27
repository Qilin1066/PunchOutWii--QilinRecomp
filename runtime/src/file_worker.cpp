#include "qilin/rt/file_worker.hpp"
#include "qilin/rt/writes_under_way.hpp"

#include <atomic>
#include <system_error>
#include <utility>

namespace qilin::rt {

void FileWorker::post(std::function<void()> job) {
    if (!job) return;
    {
        const std::lock_guard hold(mutex_);
        if (!thread_.joinable() && !stop_) {
            try {
                thread_ = std::thread([this] { run(); });
            } catch (const std::system_error&) {
                thread_ = std::thread();  // (no thread to be had: the job runs here)
            }
        }
        if (thread_.joinable()) {
            jobs_.push_back(std::move(job));
            write_posted();
            job = nullptr;
        }
    }
    if (!job) {
        wake_.notify_one();
        return;
    }
    write_posted();
    const WriteRunning running;
    try {
        job();
    } catch (...) {
    }
}

void FileWorker::run() {
    std::unique_lock hold(mutex_);
    for (;;) {
        wake_.wait(hold, [this] { return !jobs_.empty() || stop_; });
        if (jobs_.empty()) return;  // stopping, with nothing left to run
        std::function<void()> job = std::move(jobs_.front());
        jobs_.pop_front();
        running_ = true;
        hold.unlock();
        {
            const WriteRunning running;
            try {
                job();
            } catch (...) {
            }
        }
        job = nullptr;  // (what it holds let go of off the lock too)
        hold.lock();
        running_ = false;
        if (jobs_.empty()) idle_.notify_all();
    }
}

bool FileWorker::wait(std::chrono::milliseconds limit) {
    std::unique_lock hold(mutex_);
    if (thread_.joinable() && std::this_thread::get_id() == thread_.get_id()) return false;
    const auto done = [this] { return jobs_.empty() && !running_; };
    if (limit == std::chrono::milliseconds::max()) {
        idle_.wait(hold, done);
        return true;
    }
    return idle_.wait_for(hold, limit, done);
}

size_t FileWorker::waiting() {
    const std::lock_guard hold(mutex_);
    return jobs_.size() + (running_ ? 1 : 0);
}
bool FileWorker::busy() {
    const std::lock_guard hold(mutex_);
    return !jobs_.empty() || running_;
}

FileWorker::~FileWorker() {
    {
        const std::lock_guard hold(mutex_);
        stop_ = true;
    }
    wake_.notify_one();
    if (thread_.joinable() && std::this_thread::get_id() != thread_.get_id()) thread_.join();
}

namespace {
std::atomic<FileWorker*> g_files{nullptr};
}

FileWorker& file_worker() {
    static FileWorker* const worker = [] {
        FileWorker* const made = new FileWorker;  // never destroyed: see the header
        g_files.store(made, std::memory_order_release);
        return made;
    }();
    return *worker;
}

bool wait_for_files(std::chrono::milliseconds limit) {
    FileWorker* const worker = g_files.load(std::memory_order_acquire);
    return !worker || worker->wait(limit);
}

}  // namespace qilin::rt
