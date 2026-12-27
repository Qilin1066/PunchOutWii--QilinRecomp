#pragma once
// Files written off the thread that asked: the settings saved by a key pressed in play (F3, F11), the
// menu closing, an F9 capture's archive, the Wii Remote's settings the game keeps. Each is made
// durable with a sync (10-150 ms on a hard disk, more on a busy or network one), and an F9 archive
// is megabytes of PNG to encode first; on the thread that presents, or on the game's, that stopped
// the picture or the game while it ran.

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace qilin::rt {

// Jobs run in turn, in the order posted, on a thread of their own (started by the first job), so a
// later save of the same file is written after an earlier one: the newest wins. A job reports its own
// failures (a log line, a notice handed back to the menu); an exception leaving one is dropped.
// Without a thread to be had, a job runs where it is posted, as it did before there was one.
class FileWorker {
public:
    FileWorker() = default;
    FileWorker(const FileWorker&) = delete;
    FileWorker& operator=(const FileWorker&) = delete;
    ~FileWorker();  // runs what is left, then joins

    void post(std::function<void()> job);
    // True once every job posted before it has run; false if `limit` passed first. From a job (the
    // worker's own thread) it returns false at once rather than wait for itself.
    bool wait(std::chrono::milliseconds limit = std::chrono::milliseconds::max());
    bool busy();  // a job queued or running
    // How many wait or run: on a disk that has stopped answering, what holds much memory isn't added to them.
    size_t waiting();

private:
    void run();
    std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::deque<std::function<void()>> jobs_;
    bool running_ = false, stop_ = false;
    std::thread thread_;
};

// The program's: started at first use and never destroyed (the program ends with _Exit, which runs no
// destructors), so whatever ends the program waits for it first: wait_for_files.
FileWorker& file_worker();
// Waits for the program's file writes, if any were posted (before_exit, the fatal-error report).
bool wait_for_files(std::chrono::milliseconds limit = std::chrono::milliseconds::max());

}  // namespace qilin::rt
