#pragma once
#include "JobQueue.h"

#include <QWidget>

class QLabel;
class QProgressBar;
class QToolButton;
class QVBoxLayout;
class QPushButton;

class QueueView : public QWidget {
    Q_OBJECT
public:
    explicit QueueView(JobQueue* queue, QWidget* parent = nullptr);

private:
    struct Row {
        int id;
        QWidget* widget;
        QLabel *name, *status;
        QProgressBar* bar;
        QToolButton *action, *reveal, *retry;
    };
    void rebuild();
    void refresh(int id);
    void updateRow(Row& row, const Job& job);

    JobQueue* m_queue;
    QVBoxLayout* m_list;
    QLabel* m_empty;
    QPushButton* m_clear;
    std::vector<Row> m_rows;
};
