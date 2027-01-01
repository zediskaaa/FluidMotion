#include "ThreadPool.h"

#include <algorithm>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/resource.h>
#include <unistd.h>
#endif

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

#ifdef _WIN32

void lowerCurrentThreadPriority() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }

size_t renderMemoryBudget() {
    MEMORYSTATUSEX status{ sizeof(status) };
    const size_t physical = GlobalMemoryStatusEx(&status) ? size_t(status.ullTotalPhys) : size_t(8) << 30;
    return std::min<size_t>(physical / 5, size_t(3) << 30);
}

#else

void lowerCurrentThreadPriority() { setpriority(PRIO_PROCESS, gettid(), 5); }   // on Linux this is one thread

/// A phone has no page file: whoever takes too much is closed by the system.
size_t renderMemoryBudget() {
    const long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
    const size_t physical = pages > 0 && size > 0 ? size_t(pages) * size_t(size) : size_t(4) << 30;
    return std::min<size_t>(physical / 8, size_t(3) << 29);
}

#endif

int hardwareThreads() { return std::max(1u, std::thread::hardware_concurrency()); }

} // namespace fm
