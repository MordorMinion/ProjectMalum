/* malum-kext/fair_lock.hpp with threads that want the lock again as soon as they have let it go (tests/test_fair_lock.py) */
#include "fair_lock.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

struct Host {
    std::mutex mutex;
    std::condition_variable changed;
    bool init() { return true; }
    void lock() { mutex.lock(); }
    void unlock() { mutex.unlock(); }
    void sleep(void *) {
        std::unique_lock held(mutex, std::adopt_lock);
        changed.wait(held);
        held.release();
    }
    void wake(void *) { changed.notify_all(); }
};
using Lock = malum::FairLockOf<Host>;

int main() {
    constexpr int kThreads = 4, kEach = 200;
    Lock lock;
    if (!lock.init()) return 1;
    int inside = 0, together = 0;
    std::vector<int> order;
    std::atomic<int> ready{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
            ++ready;
            while (ready != kThreads)
                std::this_thread::yield();
            for (int i = 0; i < kEach; ++i) {
                const malum::ScopedTurn turn(lock);
                together += ++inside != 1;
                order.push_back(t);
                std::this_thread::sleep_for(std::chrono::microseconds(100));
                --inside;
            }
        });
    for (auto &thread : threads)
        thread.join();
    /* The most turns that the others had before one of a thread: with a queue the other three. On a busy computer a thread may be late to
     * ask again, which is no fault of the lock; with an ordinary one, some have to wait until another has had all of its turns. */
    int longest = 0, last[kThreads] = {-1, -1, -1, -1};
    for (int n = 0; n < int(order.size()); ++n) {
        longest = std::max(longest, n - last[order[n]] - 1);
        last[order[n]] = n;
    }
    std::printf("%zu turns, together %d, others before one at most %d\n", order.size(), together, longest);
    const bool ok = order.size() == kThreads * kEach && together == 0 && longest <= kEach / 10;
    std::puts(ok ? "ok" : "FAILED");
    return !ok;
}
