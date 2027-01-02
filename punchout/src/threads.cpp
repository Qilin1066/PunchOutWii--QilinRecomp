// Threads, mutexes, condition variables, message queues and alarms
// (revolution/os's OSThread, OSMutex, OSMessage, OSAlarm), natively.
//
// Each guest thread runs on a host thread of its own, with its own registers
// (a Cpu), and exactly one of them runs at a time: the scheduler hands the
// guest CPU over where the guest OS would switch, namely when the running thread
// blocks or yields, or when it wakes a thread of higher priority. Interrupts
// arrive at safe points (os.hpp), so preemption by an interrupt's wake-up
// happens there too. The rules are the OS's: priorities 0 (highest) to 31,
// first come first served within one, suspend counts, threads created
// suspended.
//
// Guest structures stay up to date where the game can read them: an OSThread's
// state, suspend count, priority and exit value, the current thread at
// 0x800000E4, a mutex's owner and count, a message queue's ring. Who waits on
// what is kept here, by the guest address of the queue waited on.
#include <algorithm>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX  // MinGW defines it already
#define NOMINMAX  // windows.h's min and max macros would break std::min
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#endif

#include "boot.hpp"
#include "build.hpp"
#include "os.hpp"
#include "threads.hpp"
#include "priority.hpp"
#include "qilin/rt/report.hpp"

namespace punchout {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

// OSThread (0x318 bytes): its OSContext, then these.
constexpr uint32_t kState = 0x2C8, kAttr = 0x2CA, kSuspend = 0x2CC, kPriority = 0x2D0, kBase = 0x2D4, kVal = 0x2D8,
                   kQueue = 0x2DC, kQueueJoin = 0x2E8, kStackBase = 0x304, kStackEnd = 0x308;
enum : uint16_t { kReady = 1, kRunning = 2, kWaiting = 4, kMoribund = 8 };
constexpr uint32_t kCurrentThread = 0x800000E4u, kDefaultThreadPtr = 0x800000D8u;
constexpr uint32_t kActiveHead = 0x800000DCu, kActiveTail = 0x800000E0u;
// The build's places (build.hpp), from init_threads on.
uint32_t g_default_thread = 0;   // __OSThreadInit's DefaultThread
uint32_t g_main_stack_end = 0;   // _stack_end
uint32_t g_os_exit_thread = 0;   // OSExitThread: a new thread's return address
uint32_t g_fpu_context_flag = 0; // __OSErrorTable[16]: OSCreateThread fills FPRs with -1 when set
constexpr size_t kHostStack = 16u << 20;

struct ThreadCancelled {};

struct ThreadExit {
    uint32_t value;
};

struct Thread {
    uint32_t guest = 0;
    Cpu* cpu = nullptr;          // the main thread's lives in start_game
    std::unique_ptr<Cpu> own;    // other threads' here
    int priority = 16;           // the one it runs at: its own, or a higher one lent by a mutex's waiter
    int wanted_priority = 16;
    int base = 16;               // its own
    int suspend = 0;
    uint16_t state = kReady;
    bool detached = false;
    bool enabled = true;         // its interrupt-enable flag while it isn't running
    uint32_t waiting_on = 0;     // the queue it sleeps on, or 0
    uint32_t entry = 0;
    bool started = false, go = false;
    bool cancelled = false;  // under g_lock: wake a parked host so it can unwind
    bool cancel_pending = false;  // cancelled by an interrupt's handler while it ran: it ends when the interrupt is over
    uint64_t sleep_generation = 0;
    std::condition_variable cv;
    std::vector<uint32_t> mutexes;  // held, for OSExitThread's unlock
};

// Never destroyed: parked guest threads wait on their condition variables to the end, and
// glibc's pthread_cond_destroy blocks on one with a waiter if anything runs static destructors.
std::mutex& g_lock = *new std::mutex;  // guards the hand-over (go flags, condition variables)
std::map<uint32_t, std::shared_ptr<Thread>>& g_threads = *new std::map<uint32_t, std::shared_ptr<Thread>>;
Thread* g_current = nullptr;
std::deque<Thread*> g_ready[32];
std::map<uint32_t, std::deque<Thread*>> g_waiters;
std::set<uint32_t> g_owned;  // the mutexes that have an owner

void store(Thread* t) {
    // A finished thread reads as moribund until it's joined, then as 0; a detached one as 0 at
    // once, as the OS leaves it (OSExitThread, OSCancelThread, OSJoinThread).
    rt::poke16(t->guest + kState, t->state == kMoribund && t->detached ? 0 : t->state);
    rt::poke32(t->guest + kSuspend, static_cast<uint32_t>(t->suspend));
    rt::poke32(t->guest + kPriority, static_cast<uint32_t>(t->priority));
    rt::poke32(t->guest + kQueue, t->waiting_on);
}

Thread* thread_at(Cpu& c, uint32_t guest) {
    const auto it = g_threads.find(guest);
    if (it == g_threads.end()) rt::fatal(&c, "%08X isn't a thread OSCreateThread made", guest);
    return it->second.get();
}

void make_ready(Thread* t) {
    t->state = kReady;
    t->waiting_on = 0;
    if (t->suspend == 0) g_ready[t->priority].push_back(t);
    store(t);
}
void unready(Thread* t) {
    auto& q = g_ready[t->priority];
    for (auto it = q.begin(); it != q.end(); ++it)
        if (*it == t) {
            q.erase(it);
            return;
        }
}
Thread* best_ready() {
    for (auto& q : g_ready)
        if (!q.empty()) return q.front();
    return nullptr;
}

void host_main(Thread* t);
void recompute_priorities();

void start_host(Thread* t) {
    t->started = true;
    // A cancelled guest address can be reused before its old host has unwound.
    // The host keeps its own reference until it has stopped touching the thread.
    auto* lifetime = new std::shared_ptr<Thread>(g_threads.at(t->guest));
    run_on_host_thread([](void* p) {
        std::shared_ptr<Thread> keep = std::move(*static_cast<std::shared_ptr<Thread>*>(p));
        delete static_cast<std::shared_ptr<Thread>*>(p);
        host_main(keep.get());
    }, lifetime);
}

// Hand the guest CPU to `next`; unless `leaving`, wait until it comes back.
void switch_to(Thread* next, bool leaving = false) {
    // Keep the notified condition variable alive even if the other host
    // finishes and its guest address is immediately reused before we park.
    const auto keep_next = g_threads.at(next->guest);
    next = keep_next.get();
    Thread* me = g_current;
    me->enabled = interrupts_enabled();
    unready(next);
    next->state = kRunning;
    store(next);
    g_current = next;
    rt::poke32(kCurrentThread, next->guest);
    if (!next->started) start_host(next);
    {
        std::lock_guard l(g_lock);
        next->go = true;
    }
    next->cv.notify_one();
    if (leaving) return;
    std::unique_lock l(g_lock);
    me->cv.wait(l, [me] { return me->go || me->cancelled; });
    if (me->cancelled) {
        // The main thread, cancelled by another: Wii Party's shut-down does so before
        // OSShutdownSystem. It runs outside host_main, where ThreadCancelled is caught, and closing the
        // window ended in a crash report: it never runs again, and waits here for the program's end.
        if (me->guest == g_default_thread) {
            l.unlock();
            for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
        }
        throw ThreadCancelled{};
    }
    me->go = false;
    l.unlock();
    set_interrupts_enabled(me->enabled);
}

// A thread an interrupt's handler cancelled while it ran (OSCancelThread) ends as it gets the CPU
// back with the interrupt over, its exit value left as it was, as the OS's cancel leaves it.
void end_if_cancelled(Thread* t) {
    if (t->cancel_pending && !in_interrupt()) {
        t->cancel_pending = false;  // (once: what its end runs isn't cancelled again)
        throw ThreadExit{rt::peek32(t->guest + kVal)};
    }
}

// The running thread can't go on (it waits, is suspended, or has exited): run
// another, or, with none ready, act as the OS's idle loop until an interrupt
// readies one. Returns when this thread runs again (never if `leaving`).
void block(Cpu& c, bool leaving = false) {
    Thread* me = g_current;
    for (;;) {
        if (Thread* next = best_ready()) {
            if (next == me) {  // woken while still on its own host thread
                unready(me);
                me->state = kRunning;
                store(me);
                if (!leaving) end_if_cancelled(me);
                return;
            }
            switch_to(next, leaving);
            if (!leaving) end_if_cancelled(me);
            return;
        }
        if (deliver_interrupts_idle(c)) continue;
        bool exact;
        const uint64_t deadline = next_timer_deadline(exact);
        if (deadline == UINT64_MAX && !has_pending_interrupts())
            rt::fatal(&c, "every guest thread is waiting, and nothing is left to wake one (deadlock)");
        const uint64_t now = time_base();
        if (deadline > now)  // (a second at most: no deadline, only an interrupt pending, mustn't overflow the product)
            idle_sleep(std::min<uint64_t>(deadline - now, kTimerHz) * 1000000000 / kTimerHz, exact && deadline - now <= kTimerHz);
    }
}

void host_main(Thread* t) {
    {
        std::unique_lock l(g_lock);
        t->cv.wait(l, [t] { return t->go || t->cancelled; });
        if (t->cancelled) return;
        t->go = false;
    }
    set_interrupts_enabled(true);  // a new thread's context has interrupts on
    rt::set_thread_cpu(t->cpu);    // for a crash report's call stack
    uint32_t value;
    try {
        rt::call(*t->cpu, t->entry);
        value = t->cpu->r[3];
    } catch (const ThreadCancelled&) {
        return;  // cancellation already released locks and handed on the guest CPU
    } catch (const ThreadExit& e) {
        value = e.value;
    }
    finish_thread(*t->cpu, value);
}

// Ready every thread sleeping on `queue`, without switching. True if any.
bool wake_waiters(uint32_t queue) {
    const auto it = g_waiters.find(queue);
    if (it == g_waiters.end() || it->second.empty()) return false;
    std::deque<Thread*> woken = std::move(it->second);
    g_waiters.erase(it);
    // (Only those still asleep on this queue: one woken another way that sleeps on another queue
    // by now was readied from there, and listed there still.)
    for (Thread* t : woken)
        if (t->state == kWaiting && t->waiting_on == queue) make_ready(t);
    if (g_owned.contains(queue)) recompute_priorities();
    return true;
}

void leave_queue(Thread* t) {
    if (!t->waiting_on) return;
    auto& q = g_waiters[t->waiting_on];
    for (auto it = q.begin(); it != q.end(); ++it)
        if (*it == t) {
            q.erase(it);
            break;
        }
}
// The running thread put to sleep on `queue`; `block_now`: another runs from here (else the interrupt
// whose handler this is switches at its end, preempt).
void enqueue_self(Cpu& c, uint32_t queue, bool block_now) {
    Thread* me = g_current;
    unready(me);  // (woken again already, by the same handler)
    leave_queue(me);
    me->state = kWaiting;
    me->waiting_on = queue;
    store(me);
    g_waiters[queue].push_back(me);
    if (g_owned.contains(queue)) recompute_priorities();
    if (block_now) block(c);
}
void sleep_on(Cpu& c, uint32_t queue) { enqueue_self(c, queue, true); }

// Switch to a thread readied by the running one, if it outranks it.
void reschedule(Cpu& c) {
    if (in_interrupt()) return;  // the interrupt's end switches (preempt)
    Thread* me = g_current;
    Thread* best = best_ready();
    if (best && best->priority < me->priority) {
        make_ready(me);
        switch_to(best);
    }
    (void)c;
}

// ---- alarms: by guest address; an OSAlarm keeps its handler at +0 and the
// time it fires at +8, for code that reads them.
struct Alarm {
    uint64_t fire = 0, period = 0;
    uint32_t handler = 0;
    uint64_t generation = 0;
    uint64_t order = 0;  // when it went into the OS's alarm queue (g_order)
    bool posted = false;  // periodic: a firing waits for its interrupt, out of the queue till then
};
std::map<uint32_t, Alarm> g_alarms;
uint64_t g_generation = 0, g_order = 0;
struct Wake {
    uint64_t at;
    uint32_t thread;
    uint64_t generation;
    uint64_t order;
};
uint64_t g_sleep_generation = 0;
std::vector<Wake> g_sleepers;  // OSSleepTicks
int resume(Cpu& c, Thread* t);

void poll_alarms() {
    const uint64_t now = time_base();
    // What is due goes to the interrupts in the order the OS's alarm queue fires it: by time, and
    // among equal times in the order set (InsertAlarm puts an alarm after those of its time), not
    // by the alarms' addresses. (Several are due at once after a stretch with no safe point.)
    struct Due {
        uint64_t fire, order;
        std::function<void(Cpu&)> work;
    };
    std::vector<Due> due;
    for (auto& [a, al] : g_alarms) {
        if (al.handler == 0 || al.posted || al.fire > now) continue;
        const uint64_t gen = al.generation;
        const uint32_t handler = al.handler, alarm = a;
        due.push_back({al.fire, al.order, {}});
        // A periodic alarm goes back into the queue when its interrupt is taken, as the OS's
        // DecrementerExceptionCallback reinserts it (InsertAlarm) after the time then, just before
        // the handler: so a firing still waiting (interrupts off) is the only one, however many
        // periods pass meanwhile.
        if (al.period) {
            al.posted = true;
        } else {
            al.handler = 0;  // one-shot: disarmed before its handler runs
        }
        due.back().work = [alarm, handler, gen](Cpu& c) {
            const auto it = g_alarms.find(alarm);
            if (it == g_alarms.end() || it->second.generation != gen) return;  // cancelled or set again since
            Alarm& armed = it->second;
            if (armed.period) {
                const uint64_t t = time_base();
                if (armed.fire <= t) armed.fire += armed.period * ((t - armed.fire) / armed.period + 1);
                armed.order = ++g_order;
                armed.posted = false;
                note_deadline(armed.fire);
                rt::poke32(alarm + 8, static_cast<uint32_t>(armed.fire >> 32));
                rt::poke32(alarm + 12, static_cast<uint32_t>(armed.fire));
            } else {
                g_alarms.erase(it);
                rt::poke32(alarm, 0);
            }
            guest_callback(c, handler, alarm, g_current ? g_current->guest : 0);
        };
    }
    for (size_t i = 0; i < g_sleepers.size();) {
        if (g_sleepers[i].at <= now) {
            const uint32_t t = g_sleepers[i].thread;
            const uint64_t generation = g_sleepers[i].generation;
            due.push_back({g_sleepers[i].at, g_sleepers[i].order, [t, generation](Cpu& c) {  // the OS's SleepAlarmHandler: OSResumeThread
                const auto it = g_threads.find(t);
                if (it != g_threads.end() && it->second->sleep_generation == generation) resume(c, it->second.get());
            }});
            g_sleepers.erase(g_sleepers.begin() + static_cast<long>(i));
        } else {
            ++i;
        }
    }
    std::ranges::sort(due, [](const Due& x, const Due& y) { return x.fire != y.fire ? x.fire < y.fire : x.order < y.order; });
    for (Due& d : due) post_interrupt(std::move(d.work));
}
// A periodic alarm that comes more often than the retrace feeds a stream rather than marking a
// moment (nw4r's remote speakers: a block of their sound every 6.7 ms, into a queue of 7 to
// 27 ms, speaker.hpp): with every thread blocked it may come as late as the OS's timer slack
// (os.hpp, add_timer_source), which spares the yielding before each, 150 a second. The others,
// and the threads sleeping until a time, are met on time; so is one of these due within 2 ms
// before a retrace or one of those (next_timer_deadline).
bool streaming(const Alarm& al) { return al.period != 0 && al.period < kTimerHz / 60; }
uint64_t alarm_deadline(bool stream) {
    uint64_t t = UINT64_MAX;
    for (const auto& [a, al] : g_alarms)
        if (al.handler && !al.posted && streaming(al) == stream) t = std::min(t, al.fire);
    if (!stream)
        for (const auto& s : g_sleepers) t = std::min(t, s.at);
    return t;
}

void arm(uint32_t a, uint64_t fire, uint64_t period, uint32_t handler) {
    Alarm& al = g_alarms[a];
    al = {fire, period, handler, ++g_generation, ++g_order, false};
    note_deadline(fire);  // for a lifted loop running when it comes (the poll clock)
    rt::poke32(a, handler);
    rt::poke32(a + 8, static_cast<uint32_t>(fire >> 32));
    rt::poke32(a + 12, static_cast<uint32_t>(fire));
    rt::poke32(a + 0x18, static_cast<uint32_t>(period >> 32));
    rt::poke32(a + 0x1C, static_cast<uint32_t>(period));
}
uint64_t arg64(const Cpu& c, unsigned r) { return uint64_t{c.r[r]} << 32 | c.r[r + 1]; }

// ---- the API: threads
void OSGetCurrentThread(Cpu& c) { c.r[3] = g_current->guest; }

void OSCreateThread(Cpu& c) {  // (thread, func, param, stack, stackSize, priority, attr) -> BOOL
    const uint32_t t = c.r[3], func = c.r[4], param = c.r[5], stack = c.r[6], size = c.r[7], attr = c.r[9];
    const int32_t prio = static_cast<int32_t>(c.r[8]);
    if (prio < 0 || prio > 31) {
        c.r[3] = 0;
        return;
    }
    if (auto it = g_threads.find(t); it != g_threads.end()) {
        if (it->second->state != kMoribund && it->second->state != 0)
            rt::fatal(&c, "OSCreateThread on %08X, a thread that is still alive", t);
        g_threads.erase(it);
    }
    auto th = std::make_shared<Thread>();
    th->guest = t;
    th->own = std::make_unique<Cpu>(rt::new_cpu());
    th->cpu = th->own.get();
    th->priority = th->base = prio;
    th->suspend = 1;
    th->state = kReady;
    th->detached = attr & 1;
    th->entry = func;
    Cpu& n = *th->cpu;
    const uint32_t top = stack & ~7u;
    rt::poke32(top - 8, 0);
    rt::poke32(top - 4, 0);
    n.r[1] = top - 8;
    n.r[2] = c.r[2];
    n.r[13] = c.r[13];
    n.r[3] = param;
    n.lr = g_os_exit_thread;
    if (rt::peek32(g_fpu_context_flag) != 0)
        for (int i = 0; i < 32; ++i) n.ps0[i] = n.ps1[i] = std::bit_cast<double>(~uint64_t{0});
    // The guest's OSThread, as OSCreateThread fills it.
    std::memset(rt::guest_ptr(t + kState), 0, 0x318 - kState);
    rt::poke16(t + kAttr, static_cast<uint16_t>(attr & 1));
    rt::poke32(t + kBase, static_cast<uint32_t>(prio));
    rt::poke32(t + kVal, 0xFFFFFFFFu);
    rt::poke32(t + kStackBase, stack);
    rt::poke32(t + kStackEnd, stack - size);
    rt::poke32(stack - size, 0xDEADBABEu);
    Thread* p = th.get();
    g_threads[t] = std::move(th);
    store(p);
    c.r[3] = 1;
}

int resume(Cpu& c, Thread* t) {  // OSResumeThread's work: the suspend count before
    const int was = t->suspend;
    if (t->suspend > 0 && --t->suspend == 0 && t->state == kReady) make_ready(t);
    store(t);
    recompute_priorities();
    reschedule(c);
    return was;
}
void OSResumeThread(Cpu& c) {  // (thread) -> the suspend count before
    Thread* t = thread_at(c, c.r[3]);
    c.r[3] = static_cast<uint32_t>(resume(c, t));
}

void OSSuspendThread(Cpu& c) {  // (thread) -> the suspend count before
    Thread* t = thread_at(c, c.r[3]);
    const int was = t->suspend++;
    c.r[3] = static_cast<uint32_t>(was);
    if (was == 0) {
        if (t == g_current) {
            if (t->state == kReady) unready(t);           // (woken by the same handler)
            if (t->state != kWaiting) t->state = kReady;  // ready, but held until resumed
            store(t);
            recompute_priorities();
            // In an interrupt's handler the switch waits for the handler's end (preempt): switched here,
            // the next thread ran as if inside the interrupt, and nothing was delivered to it. (Wii Fit's.)
            if (in_interrupt()) return;
            block(c);
            c.r[3] = static_cast<uint32_t>(was);
            return;
        }
        if (t->state == kReady) unready(t);
    }
    store(t);
    recompute_priorities();
    reschedule(c);
}

void OSYieldThread(Cpu& c) {
    // A yield is how the guest waits for others in a loop: a safe point, so an
    // interrupt (a read finishing, the retrace) can arrive, as it would mid-loop.
    deliver_interrupts(c);
    if (in_interrupt()) return;  // (a handler's yield: the interrupt's end switches, if anything)
    Thread* me = g_current;
    Thread* best = best_ready();
    if (best && best->priority <= me->priority) {
        make_ready(me);
        switch_to(best);
    }
}

void OSExitThread(Cpu& c) {
    if (g_current->guest == g_default_thread) rt::fatal(&c, "the main thread called OSExitThread");
    throw ThreadExit{c.r[3]};
}

void release_mutex(Thread* me, uint32_t m);

void OSCancelThread(Cpu& c) {
    Thread* t = thread_at(c, c.r[3]);
    // One that has ended: nothing, as the OS's switch on the state does (it would wake the
    // thread's join queue a second time).
    if (t->state == kMoribund || t->state == 0) return;
    // (The main thread runs outside host_main, where ThreadExit is caught: said, as OSExitThread
    // says it, rather than ending the program on an exception nothing catches.)
    if (t == g_current && t->guest == g_default_thread) rt::fatal(&c, "the main thread cancelled itself (OSCancelThread)");
    if (t == g_current) {
        if (in_interrupt()) {
            // An interrupt's handler (an alarm's) cancels the thread it interrupted. That thread's stack
            // is under the handler's: unwound from here, the handler went no further, and no interrupt was
            // delivered again (the game stood still). It ends when the interrupt is over, as the OS's
            // reschedule at the interrupt's end leaves it; asleep or held, it wakes to end.
            t->cancel_pending = true;
            t->suspend = 0;
            if (t->state == kWaiting) leave_queue(t);
            if (t->state != kRunning) unready(t), make_ready(t);
            return;
        }
        throw ThreadExit{rt::peek32(t->guest + kVal)};  // the OS's leaves the value alone
    }
    if (t->state == kReady) unready(t);
    leave_queue(t);
    // Unlock and wake without switching until cancellation is fully recorded.
    for (uint32_t m : std::vector(t->mutexes)) {
        release_mutex(t, m);
        wake_waiters(m);
    }
    t->state = kMoribund;
    t->waiting_on = 0;
    t->sleep_generation = 0;
    std::erase_if(g_sleepers, [t](const Wake& wake) { return wake.thread == t->guest; });
    store(t);
    {
        std::lock_guard lock(g_lock);
        t->cancelled = true;
    }
    t->cv.notify_one();
    wake_waiters(t->guest + kQueueJoin);
    recompute_priorities();
    reschedule(c);
}

// (thread, val*) -> BOOL, as the OS's (Wii Play's copy, 8004E800): a thread still running is waited for by one
// joiner only (another finds the join queue taken and doesn't wait). A moribund one gives its
// value and is let go: its state reads 0, and a second join of it is FALSE (the OS's would
// sleep for good).
void OSJoinThread(Cpu& c) {
    Thread* t = thread_at(c, c.r[3]);
    const auto keep = g_threads.at(t->guest);  // alive while this waits, should its address be reused
    const uint32_t out = c.r[4], join = t->guest + kQueueJoin;
    if (!t->detached && t->state != kMoribund && t->state != 0) {
        if (const auto it = g_waiters.find(join); it != g_waiters.end() && !it->second.empty()) {
            c.r[3] = 0;
            return;
        }
        sleep_on(c, join);
    }
    if (t->state != kMoribund || t->detached) {
        c.r[3] = 0;
        return;
    }
    if (out) rt::poke32(out, rt::peek32(t->guest + kVal));
    t->state = 0;
    store(t);
    c.r[3] = 1;
}

void OSSleepThread(Cpu& c) { enqueue_self(c, c.r[3], !in_interrupt()); }  // (in a handler: at its end)
void OSWakeupThread(Cpu& c) { wake_all(c, c.r[3]); }
void OSInitThreadQueue(Cpu& c) {  // (also OSInitCond)
    rt::poke32(c.r[3], 0);
    rt::poke32(c.r[3] + 4, 0);
    // A queue made again where an old one was (a stack object): its sleepers aren't this one's,
    // as OSInitMutex and OSInitMessageQueue already forget theirs.
    g_waiters.erase(c.r[3]);
}

// (OSTime ticks): r3:r4. As the OS's (Wii Play 8004F180): an alarm set for the time, whose
// handler resumes the thread (8004F100), then OSSuspendThread of itself, then the alarm
// cancelled. So the sleeper reads as ready and suspended, and an OSResumeThread of it from
// another thread or a handler wakes it early, as on the console.
void OSSleepTicks(Cpu& c) {
    const uint64_t ticks = arg64(c, 3);
    Thread* me = g_current;
    if (frame_sleep_over(me, ticks)) return;
    const uint64_t generation = me->sleep_generation = ++g_sleep_generation;
    g_sleepers.push_back({time_base() + ticks, me->guest, generation, ++g_order});
    c.r[3] = me->guest;
    OSSuspendThread(c);
    if (in_interrupt()) return;  // (a handler's: the interrupted thread sleeps from its end on, until the time)
    std::erase_if(g_sleepers, [generation](const Wake& wake) { return wake.generation == generation; });
    me->sleep_generation = 0;
}

// ---- mutexes: queue (+0), owner (+8), count (+0xC).
// Priority inheritance, as the OS's (__OSPromoteThread, __OSGetEffectivePriority): a thread
// that blocks on a mutex lends its priority to the owner, and on through whatever mutex the
// owner is itself waiting for, so a thread in between can't keep the owner (and with it the
// waiter) off the CPU; releasing a mutex takes the owner back to its own priority, or the
// best still lent to it through the mutexes it keeps.


void set_priority(Thread* t, int priority) {
    if (t->priority == priority) return;
    const bool queued = t->state == kReady && t->suspend == 0;
    if (queued) unready(t);
    t->priority = priority;
    if (queued) g_ready[priority].push_back(t);
    store(t);
}
// Rebuild effective priorities from base priorities and current live waiters.
// Starting afresh also withdraws donations after cancellation/suspension, and
// propagates that withdrawal through a chain of mutex owners. No allocation.
void recompute_priorities() {
    for (auto& [address, t] : g_threads) t->wanted_priority = t->base;
    for (size_t pass = 0; pass < g_threads.size(); ++pass) {
        bool changed = false;
        for (const auto& [address, waiter] : g_threads) {
            if (waiter->state != kWaiting || waiter->suspend || !g_owned.contains(waiter->waiting_on)) continue;
            const auto owner = g_threads.find(rt::peek32(waiter->waiting_on + 8));
            if (owner != g_threads.end() && owner->second->wanted_priority > waiter->wanted_priority) {
                owner->second->wanted_priority = waiter->wanted_priority;
                changed = true;
            }
        }
        if (!changed) break;
    }
    for (auto& [address, t] : g_threads) set_priority(t.get(), t->wanted_priority);
}

void OSInitMutex(Cpu& c) {
    std::memset(rt::guest_ptr(c.r[3]), 0, 0x18);
    g_waiters.erase(c.r[3]);
    g_owned.erase(c.r[3]);
    // A mutex made again while a thread still held it is no longer that thread's: left on its list,
    // the thread's end (or cancel) released it again later, taking it from whoever held it by then.
    for (auto& entry : g_threads) std::erase(entry.second->mutexes, c.r[3]);
}
void lock_mutex(Cpu& c, uint32_t m) {
    Thread* me = g_current;
    for (;;) {
        const uint32_t owner = rt::peek32(m + 8);
        if (owner == 0) {
            rt::poke32(m + 8, me->guest);
            rt::poke32(m + 0xC, 1);
            me->mutexes.push_back(m);
            g_owned.insert(m);
            return;
        }
        if (owner == me->guest) {
            rt::poke32(m + 0xC, rt::peek32(m + 0xC) + 1);
            return;
        }
        sleep_on(c, m);
    }
}
void release_mutex(Thread* me, uint32_t m) {
    rt::poke32(m + 8, 0);
    rt::poke32(m + 0xC, 0);
    std::erase(me->mutexes, m);
    g_owned.erase(m);
    if (me->priority != me->base) recompute_priorities();
}
void OSLockMutex(Cpu& c) { lock_mutex(c, c.r[3]); }
void OSUnlockMutex(Cpu& c) {
    const uint32_t m = c.r[3];
    Thread* me = g_current;
    if (rt::peek32(m + 8) != me->guest) return;  // as the OS: only the owner unlocks
    const uint32_t n = rt::peek32(m + 0xC) - 1;
    if (n) {
        rt::poke32(m + 0xC, n);
        return;
    }
    release_mutex(me, m);
    wake_all(c, m);
}

// ---- condition variables: a thread queue.
void OSWaitCond(Cpu& c) {  // (cond, mutex)
    const uint32_t cond = c.r[3], m = c.r[4];
    Thread* me = g_current;
    if (rt::peek32(m + 8) != me->guest) return;
    const uint32_t count = rt::peek32(m + 0xC);
    // Releasing the mutex and going to sleep on the condition are one step: the
    // OS wakes the mutex's waiters with the scheduler off (OSDisableScheduler),
    // so none of them can signal before this thread is waiting.
    release_mutex(me, m);
    wake_waiters(m);
    sleep_on(c, cond);
    lock_mutex(c, m);
    rt::poke32(m + 0xC, count);
}

// ---- message queues: send queue (+0), receive queue (+8), msgArray (+0x10),
// msgCount (+0x14), firstIndex (+0x18), usedCount (+0x1C).
void OSInitMessageQueue(Cpu& c) {  // (mq, msgArray, msgCount)
    const uint32_t mq = c.r[3];
    std::memset(rt::guest_ptr(mq), 0, 0x20);
    rt::poke32(mq + 0x10, c.r[4]);
    rt::poke32(mq + 0x14, c.r[5]);
    g_waiters.erase(mq);
    g_waiters.erase(mq + 8);
}
void OSSendMessage(Cpu& c) {  // (mq, msg, flags) -> BOOL; flags & 1: block
    const uint32_t mq = c.r[3], msg = c.r[4], flags = c.r[5];
    // (The queue's size read again after each sleep: one made again meanwhile, with another size,
    // was written through the old one, past its array, or divided by a size of 0.)
    uint32_t count = rt::peek32(mq + 0x14);
    while (count == 0 || rt::peek32(mq + 0x1C) >= count) {
        if (!(flags & 1)) {
            c.r[3] = 0;
            return;
        }
        sleep_on(c, mq);
        count = rt::peek32(mq + 0x14);
    }
    const uint32_t used = rt::peek32(mq + 0x1C);
    rt::poke32(rt::peek32(mq + 0x10) + 4 * ((rt::peek32(mq + 0x18) + used) % count), msg);
    rt::poke32(mq + 0x1C, used + 1);
    c.r[3] = 1;
    wake_all(c, mq + 8);
}
void OSJamMessage(Cpu& c) {  // (mq, msg, flags): to the front
    const uint32_t mq = c.r[3], msg = c.r[4], flags = c.r[5];
    // (The queue's size read again after each sleep: one made again meanwhile, with another size,
    // was written through the old one, past its array, or divided by a size of 0.)
    uint32_t count = rt::peek32(mq + 0x14);
    while (count == 0 || rt::peek32(mq + 0x1C) >= count) {
        if (!(flags & 1)) {
            c.r[3] = 0;
            return;
        }
        sleep_on(c, mq);
        count = rt::peek32(mq + 0x14);
    }
    const uint32_t first = (rt::peek32(mq + 0x18) + count - 1) % count;
    rt::poke32(mq + 0x18, first);
    rt::poke32(rt::peek32(mq + 0x10) + 4 * first, msg);
    rt::poke32(mq + 0x1C, rt::peek32(mq + 0x1C) + 1);
    c.r[3] = 1;
    wake_all(c, mq + 8);
}
void OSReceiveMessage(Cpu& c) {  // (mq, msg*, flags) -> BOOL
    const uint32_t mq = c.r[3], out = c.r[4], flags = c.r[5];
    while (rt::peek32(mq + 0x1C) == 0) {
        if (!(flags & 1)) {
            c.r[3] = 0;
            return;
        }
        sleep_on(c, mq + 8);
    }
    const uint32_t first = rt::peek32(mq + 0x18);
    if (out) rt::poke32(out, rt::peek32(rt::peek32(mq + 0x10) + 4 * first));
    rt::poke32(mq + 0x18, (first + 1) % rt::peek32(mq + 0x14));
    rt::poke32(mq + 0x1C, rt::peek32(mq + 0x1C) - 1);
    c.r[3] = 1;
    wake_all(c, mq);
}

// ---- alarms
void OSCreateAlarm(Cpu& c) {
    g_alarms.erase(c.r[3]);
    rt::poke32(c.r[3], 0);
    rt::poke32(c.r[3] + 4, 0);
}
void OSSetAlarm(Cpu& c) { arm(c.r[3], time_base() + arg64(c, 5), 0, c.r[7]); }  // (alarm, ticks, handler)
void OSSetPeriodicAlarm(Cpu& c) {  // (alarm, start, period, handler)
    const uint64_t start = arg64(c, 5), period = arg64(c, 7), now = time_base();
    if (period == 0) rt::fatal(&c, "OSSetPeriodicAlarm with a period of 0");
    // As the OS's InsertAlarm: a start before now moves on to its first period after now.
    const uint64_t fire = start >= now ? start : start + period * ((now - start) / period + 1);
    arm(c.r[3], fire, period, c.r[9]);
    rt::poke32(c.r[3] + 0x20, static_cast<uint32_t>(start >> 32));
    rt::poke32(c.r[3] + 0x24, static_cast<uint32_t>(start));
}
void OSCancelAlarm(Cpu& c) {
    g_alarms.erase(c.r[3]);
    rt::poke32(c.r[3], 0);
}
void OSSetAlarmUserData(Cpu& c) { rt::poke32(c.r[3] + 0x28, c.r[4]); }
void OSGetAlarmUserData(Cpu& c) { c.r[3] = rt::peek32(c.r[3] + 0x28); }

const build::Native kNatives[] = {
    {"OSGetCurrentThread", OSGetCurrentThread},
    {"OSCreateThread", OSCreateThread},
    {"OSResumeThread", OSResumeThread},
    {"OSSuspendThread", OSSuspendThread},
    {"OSYieldThread", OSYieldThread},
    {"OSExitThread", OSExitThread},
    {"OSCancelThread", OSCancelThread},
    {"OSJoinThread", OSJoinThread},
    {"OSSleepThread", OSSleepThread},
    {"OSWakeupThread", OSWakeupThread},
    {"OSInitThreadQueue", OSInitThreadQueue},
    {"OSSleepTicks", OSSleepTicks},
    {"OSInitMutex", OSInitMutex},
    {"OSLockMutex", OSLockMutex},
    {"OSUnlockMutex", OSUnlockMutex},
    {"OSInitCond", OSInitThreadQueue},
    {"OSWaitCond", OSWaitCond},
    {"OSSignalCond", OSWakeupThread},
    {"OSInitMessageQueue", OSInitMessageQueue},
    {"OSSendMessage", OSSendMessage},
    {"OSReceiveMessage", OSReceiveMessage},
    {"OSJamMessage", OSJamMessage},
    {"OSCreateAlarm", OSCreateAlarm},
    {"OSSetAlarm", OSSetAlarm},
    {"OSSetPeriodicAlarm", OSSetPeriodicAlarm},
    {"OSCancelAlarm", OSCancelAlarm},
    {"OSSetAlarmUserData", OSSetAlarmUserData},
    {"OSGetAlarmUserData", OSGetAlarmUserData},
};

}  // namespace

std::span<const rt::Provided> thread_replacements() {
    static std::vector<rt::Provided> resolved;
    return build::resolve(kNatives, resolved);
}

void init_threads(Cpu& main_cpu) {
    g_default_thread = build::at("DefaultThread");
    g_main_stack_end = build::at("_stack_end");
    g_os_exit_thread = build::at("OSExitThread");
    g_fpu_context_flag = build::at("__OSErrorTable") + 16 * 4;
    auto th = std::make_shared<Thread>();
    th->guest = g_default_thread;
    th->cpu = &main_cpu;
    th->priority = 16;
    th->state = kRunning;
    th->detached = true;
    th->started = true;
    g_current = th.get();
    // As __OSThreadInit leaves the default thread.
    const uint32_t t = g_default_thread;
    std::memset(rt::guest_ptr(t + kState), 0, 0x318 - kState);
    rt::poke16(t + kAttr, 1);
    rt::poke32(t + kBase, 16);
    rt::poke32(t + kVal, 0xFFFFFFFFu);
    rt::poke32(t + kStackBase, build::at("_stack_addr"));
    rt::poke32(t + kStackEnd, g_main_stack_end);
    rt::poke32(g_main_stack_end, 0xDEADBABEu);
    rt::poke32(kDefaultThreadPtr, t);
    rt::poke32(kCurrentThread, t);
    rt::poke32(kActiveHead, t);
    rt::poke32(kActiveTail, t);
    store(th.get());
    g_threads[t] = std::move(th);
    add_timer_source(poll_alarms, [] { return alarm_deadline(false); }, true);  // (a thread sleeping until then)
    add_timer_source([] {}, [] { return alarm_deadline(true); });              // (polled with the others)
}

void wake_all(Cpu& c, uint32_t queue) {
    if (wake_waiters(queue)) reschedule(c);
}

void wait_on(Cpu& c, uint32_t queue) { sleep_on(c, queue); }
bool guest_threads_running() { return g_current != nullptr; }
const void* running_thread() { return g_current; }

void run_on_host_thread(void (*fn)(void*), void* arg) {
    struct Start {
        void (*fn)(void*);
        void* arg;
    };
    auto* s = new Start{fn, arg};
#if defined(_WIN32)
    // (Refused, for want of memory say: asked again for two seconds, as rt::needed_thread.)
    HANDLE h = nullptr;
    for (int tries = 0; !h && tries <= 40; ++tries) {
        if (tries) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        h = CreateThread(nullptr, kHostStack, [](LPVOID p) -> DWORD {
        std::unique_ptr<Start> st(static_cast<Start*>(p));
        set_this_thread_priority(Priority::high);  // the game's threads pace its frames
        rt::prepare_crash_stack();                 // lifted calls nest deep: an overflow is reported too
        st->fn(st->arg);
        return 0;
        }, s, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    }
    if (!h) rt::fatal(nullptr, "cannot start a host thread (error %lu): close other programs and try again", GetLastError());
    CloseHandle(h);
#else
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, kHostStack);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t id;
    int refused = EAGAIN;
    for (int tries = 0; refused == EAGAIN && tries <= 40; ++tries) {
        if (tries) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        refused = pthread_create(&id, &a, [](void* p) -> void* {
            std::unique_ptr<Start> st(static_cast<Start*>(p));
            set_this_thread_priority(Priority::high);  // the game's threads pace its frames
            rt::prepare_crash_stack();                 // lifted calls nest deep: an overflow is reported too
            st->fn(st->arg);
            return nullptr;
        }, s);
    }
    if (refused) rt::fatal(nullptr, "cannot start a host thread (%s): close other programs and try again", std::strerror(refused));
    pthread_attr_destroy(&a);
#endif
}

void preempt(Cpu& c) {
    if (!g_current) return;
    end_if_cancelled(g_current);         // (the interrupts' work is over here)
    if (g_current->state != kRunning) {  // a handler put it to sleep or suspended it
        block(c);
        return;
    }
    Thread* best = best_ready();
    if (best && best->priority < g_current->priority) {
        make_ready(g_current);
        switch_to(best);
        end_if_cancelled(g_current);
    }
}

void finish_thread(Cpu& c, uint32_t value) {
    Thread* me = g_current;
    if (!me->detached) rt::poke32(me->guest + kVal, value);  // a detached one's is never read: the OS keeps none
    // Wake without switching: a thread switched away from here would be put
    // back as ready, and a joiner would find it not yet finished.
    for (uint32_t m : std::vector(me->mutexes)) {  // the OS unlocks what an exiting thread holds
        release_mutex(me, m);
        wake_waiters(m);
    }
    me->state = kMoribund;
    store(me);
    wake_waiters(me->guest + kQueueJoin);
    block(c, true);  // the guest CPU belongs to another thread now; this host thread ends
}

std::string describe_running_thread() {
    const Thread* t = g_current;
    if (!t || !t->cpu) return "no guest thread running";
    const Cpu& c = *t->cpu;
    // snprintf, not std::format: the runtime is built for macOS 10.15, and Apple's libc++ has
    // std::format only from 13.3.
    char text[96];
    std::snprintf(text, sizeof text, "thread %08X, LR %08X, r1 %08X; back chain:", t->guest, c.lr, c.r[1]);
    std::string s = text;
    // Only words in MEM1 or MEM2 are read: read while the thread runs (the stall log), a stack word
    // can be anything, and 81800000-90000000 is no memory at all (it faulted there).
    const auto in_ram = [](uint32_t a) {
        return (a & 3) == 0 && ((a >= 0x80000000u && a + 8 <= 0x81800000u) || (a >= 0x90000000u && a + 8 <= 0x94000000u));
    };
    uint32_t sp = c.r[1];
    for (int i = 0; i < 24 && in_ram(sp); ++i) {
        const uint32_t next = rt::peek32(sp);
        if (next <= sp || !in_ram(next)) break;
        std::snprintf(text, sizeof text, " %08X", rt::peek32(next + 4));
        s += text;
        sp = next;
    }
    return s;
}

}  // namespace punchout
