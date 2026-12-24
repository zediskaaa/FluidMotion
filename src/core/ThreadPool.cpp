#include "ThreadPool.h"

#include <algorithm>
#include <windows.h>

namespace fm {

ThreadPool::ThreadPool(int threads, bool background) {
    for (int i = 0; i < std::max(1, threads); ++i)
        m_threads.emplace_back([this, background] {
            if (background) lowerCurrentThreadPriority();
            for (;;) {
                std::function<void()> task;
                {
                    std::unique_lock lock(m_mutex);
                    m_wake.wait(lock, [this] { return m_stop || !m_tasks.empty(); });
                    if (m_stop) return;
                    task = std::move(m_tasks.front());
                    m_tasks.pop_front();
                }
                task();
            }
        });
}

void ThreadPool::stop() {
    std::deque<std::function<void()>> dropped;
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
        dropped.swap(m_tasks);
    }
    m_wake.notify_all();
    for (auto& t : m_threads) if (t.joinable()) t.join();
}

void ThreadPool::submit(std::function<void()> task, bool urgent) {
    {
        std::lock_guard lock(m_mutex);
        if (m_stop) return;
        if (urgent) m_tasks.push_front(std::move(task));
        else m_tasks.push_back(std::move(task));
    }
    m_wake.notify_one();
}

void lowerCurrentThreadPriority() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }

int hardwareThreads() { return std::max(1u, std::thread::hardware_concurrency()); }

size_t physicalMemoryBytes() {
    MEMORYSTATUSEX status{ sizeof(status) };
    return GlobalMemoryStatusEx(&status) ? size_t(status.ullTotalPhys) : size_t(8) << 30;
}

} // namespace fm
