#pragma once
#include "ExportJob.h"

#include <QObject>

#include <condition_variable>

struct Job {
    enum State { Waiting, Running, Done, Failed, Cancelled };
    int id = 0;
    fm::ExportSettings settings;
    State state = Waiting;
    fm::ExportProgress progress;
    fm::ExportResult result;
    QString error;
};

/// Runs exports one after another on a background thread. Each export already uses every core.
class JobQueue : public QObject {
    Q_OBJECT
public:
    explicit JobQueue(QObject* parent = nullptr);
    ~JobQueue() override;

    int add(const fm::ExportSettings& settings);
    void cancel(int id);
    void retry(int id);
    void remove(int id);          ///< finished or waiting jobs only
    void clearFinished();
    bool isBusy() const;
    std::vector<Job> jobs() const;
    bool usesOutput(const QString& path) const;

signals:
    void listChanged();
    void jobChanged(int id);

private:
    void run();
    Job* find(int id);

    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    std::vector<Job> m_jobs;
    int m_nextId = 1;
    bool m_quit = false;
    std::atomic<bool> m_cancelCurrent = false;
    std::thread m_thread;
};
