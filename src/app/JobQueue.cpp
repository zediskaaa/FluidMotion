#include "JobQueue.h"

#include <QDir>

#include <algorithm>

JobQueue::JobQueue(QObject* parent) : QObject(parent) {
    m_thread = std::thread([this] { run(); });
}

JobQueue::~JobQueue() {
    {
        std::lock_guard lock(m_mutex);
        m_quit = true;
        m_cancelCurrent = true;
    }
    m_wake.notify_one();
    m_thread.join();
}

Job* JobQueue::find(int id) {
    const auto it = std::find_if(m_jobs.begin(), m_jobs.end(), [id](const Job& j) { return j.id == id; });
    return it == m_jobs.end() ? nullptr : &*it;
}

int JobQueue::add(const fm::ExportSettings& settings) {
    int id;
    {
        std::lock_guard lock(m_mutex);
        Job job;
        id = job.id = m_nextId++;
        job.settings = settings;
        m_jobs.push_back(std::move(job));
    }
    m_wake.notify_one();
    emit listChanged();
    return id;
}

void JobQueue::cancel(int id) {
    {
        std::lock_guard lock(m_mutex);
        Job* job = find(id);
        if (!job) return;
        if (job->state == Job::Running) m_cancelCurrent = true;
        else if (job->state == Job::Waiting) job->state = Job::Cancelled;
    }
    emit jobChanged(id);
}

void JobQueue::retry(int id) {
    {
        std::lock_guard lock(m_mutex);
        Job* job = find(id);
        if (!job || job->state == Job::Running || job->state == Job::Waiting) return;
        job->state = Job::Waiting;
        job->progress = {};
        job->result = {};
        job->error.clear();
    }
    m_wake.notify_one();
    emit jobChanged(id);
}

void JobQueue::remove(int id) {
    {
        std::lock_guard lock(m_mutex);
        std::erase_if(m_jobs, [id](const Job& j) { return j.id == id && j.state != Job::Running; });
    }
    emit listChanged();
}

void JobQueue::clearFinished() {
    {
        std::lock_guard lock(m_mutex);
        std::erase_if(m_jobs, [](const Job& j) { return j.state != Job::Running && j.state != Job::Waiting; });
    }
    emit listChanged();
}

bool JobQueue::isBusy() const {
    std::lock_guard lock(m_mutex);
    return std::any_of(m_jobs.begin(), m_jobs.end(), [](const Job& j) { return j.state == Job::Running || j.state == Job::Waiting; });
}

std::vector<Job> JobQueue::jobs() const {
    std::lock_guard lock(m_mutex);
    return m_jobs;
}

bool JobQueue::usesOutput(const QString& path) const {
    std::lock_guard lock(m_mutex);
    return std::any_of(m_jobs.begin(), m_jobs.end(), [&](const Job& j) {
        return (j.state == Job::Running || j.state == Job::Waiting) && QDir::cleanPath(j.settings.output).compare(QDir::cleanPath(path), Qt::CaseInsensitive) == 0;
    });
}

void JobQueue::run() {
    for (;;) {
        int id = 0;
        fm::ExportSettings settings;
        {
            std::unique_lock lock(m_mutex);
            const auto waiting = [this] {
                return std::find_if(m_jobs.begin(), m_jobs.end(), [](const Job& j) { return j.state == Job::Waiting; });
            };
            m_wake.wait(lock, [&] { return m_quit || waiting() != m_jobs.end(); });
            if (m_quit) return;
            Job& job = *waiting();
            job.state = Job::Running;
            id = job.id;
            settings = job.settings;
            m_cancelCurrent = false;
        }
        emit jobChanged(id);

        fm::ExportResult result;
        QString error;
        bool finished = false;
        try {
            finished = fm::runExport(settings, m_cancelCurrent, [this, id](const fm::ExportProgress& p) {
                {
                    std::lock_guard lock(m_mutex);
                    if (Job* job = find(id)) job->progress = p;
                }
                emit jobChanged(id);
            }, result);
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
        }
        {
            std::lock_guard lock(m_mutex);
            if (Job* job = find(id)) {
                job->state = !error.isEmpty() ? Job::Failed : finished ? Job::Done : Job::Cancelled;
                job->result = result;
                job->error = error;
            }
        }
        emit jobChanged(id);
    }
}
