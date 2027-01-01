#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace fm {

class ThreadPool {
public:
    /// `background` lowers thread priority so that rendering never starves the interface.
    ThreadPool(int threads, bool background);
    ~ThreadPool() { stop(); }
    void stop();     ///< drops queued tasks, waits for running ones

    void submit(std::function<void()> task, bool urgent = false);
    int size() const { return int(m_threads.size()); }

private:
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<std::function<void()>> m_tasks;
    bool m_stop = false;
    std::vector<std::thread> m_threads;
};

void lowerCurrentThreadPriority();
int hardwareThreads();
size_t renderMemoryBudget();     ///< bytes the frames in flight may take

} // namespace fm
