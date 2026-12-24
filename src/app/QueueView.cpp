#include "QueueView.h"
#include "Theme.h"

#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QToolButton>
#include <QVBoxLayout>

static QToolButton* flatButton(theme::Glyph glyph, const QString& tip) {
    auto* b = new QToolButton;
    b->setObjectName("flat");
    b->setIcon(theme::icon(glyph, theme::kMuted, 14));
    b->setIconSize({ 14, 14 });
    b->setToolTip(tip);
    b->setAccessibleName(tip);
    return b;
}

QueueView::QueueView(JobQueue* queue, QWidget* parent) : QWidget(parent), m_queue(queue) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget;
    m_list = new QVBoxLayout(content);
    m_list->setContentsMargins(16, 14, 16, 14);
    m_list->setSpacing(8);
    m_empty = new QLabel(tr("Nothing queued. Exports you start or add appear here and run one after another."));
    m_empty->setObjectName("muted");
    m_empty->setWordWrap(true);
    m_list->addWidget(m_empty);
    m_list->addStretch();
    scroll->setWidget(content);
    outer->addWidget(scroll, 1);
    m_clear = new QPushButton(tr("Clear finished"));
    m_clear->setObjectName("flat");
    outer->addWidget(m_clear, 0, Qt::AlignCenter);
    outer->addSpacing(10);
    connect(m_clear, &QPushButton::clicked, m_queue, &JobQueue::clearFinished);
    connect(m_queue, &JobQueue::listChanged, this, &QueueView::rebuild);
    connect(m_queue, &JobQueue::jobChanged, this, &QueueView::refresh);
    rebuild();
}

void QueueView::rebuild() {
    for (auto& row : m_rows) {
        row.widget->hide();   // deletion waits for the event loop
        row.widget->deleteLater();
    }
    m_rows.clear();
    const auto jobs = m_queue->jobs();
    for (const auto& job : jobs) {
        Row row{};
        row.id = job.id;
        row.widget = new QWidget;
        row.widget->setObjectName("jobRow");
        row.widget->setAttribute(Qt::WA_StyledBackground);
        auto* box = new QVBoxLayout(row.widget);
        box->setContentsMargins(12, 8, 6, 10);
        box->setSpacing(4);
        auto* top = new QHBoxLayout;
        top->setSpacing(0);
        row.name = new QLabel;
        row.name->setText(row.name->fontMetrics().elidedText(QFileInfo(job.settings.output).fileName(), Qt::ElideMiddle, 200));
        row.name->setToolTip(QDir::toNativeSeparators(job.settings.output));
        top->addWidget(row.name, 1);
        row.retry = flatButton(theme::Retry, tr("Run again"));
        row.reveal = flatButton(theme::Folder, tr("Show in folder"));
        row.action = flatButton(theme::Cancel, tr("Cancel"));
        for (auto* b : { row.retry, row.reveal, row.action }) top->addWidget(b);
        box->addLayout(top);
        row.bar = new QProgressBar;
        row.bar->setTextVisible(false);
        row.bar->setRange(0, 1000);
        box->addWidget(row.bar);
        row.status = new QLabel;
        row.status->setObjectName("muted");
        row.status->setWordWrap(true);
        box->addWidget(row.status);
        m_list->insertWidget(m_list->count() - 1, row.widget);

        const int id = job.id;
        const QString output = job.settings.output;
        connect(row.retry, &QToolButton::clicked, this, [this, id] { m_queue->retry(id); });
        connect(row.reveal, &QToolButton::clicked, this, [output] {
            QProcess::startDetached("explorer.exe", { "/select,", QDir::toNativeSeparators(output) });
        });
        connect(row.action, &QToolButton::clicked, this, [this, id] {
            for (const auto& j : m_queue->jobs())
                if (j.id == id) j.state == Job::Running || j.state == Job::Waiting ? m_queue->cancel(id) : m_queue->remove(id);
        });
        m_rows.push_back(row);
        updateRow(m_rows.back(), job);
    }
    m_empty->setVisible(jobs.empty());
    refresh(0);
}

void QueueView::refresh(int id) {
    bool finished = false;
    for (const auto& job : m_queue->jobs()) {
        finished |= job.state != Job::Waiting && job.state != Job::Running;
        for (auto& row : m_rows) if (row.id == id && job.id == id) updateRow(row, job);
    }
    m_clear->setVisible(finished);
}

void QueueView::updateRow(Row& row, const Job& job) {
    const bool active = job.state == Job::Running || job.state == Job::Waiting;
    row.bar->setVisible(job.state == Job::Running);
    row.retry->setVisible(job.state == Job::Failed || job.state == Job::Cancelled);
    row.reveal->setVisible(job.state == Job::Done);
    row.action->setIcon(theme::icon(active ? theme::Cancel : theme::Delete, theme::kMuted, 14));
    row.action->setToolTip(active ? tr("Cancel") : tr("Remove from list"));

    QString text;
    QColor color = theme::kMuted;
    const auto& p = job.progress;
    switch (job.state) {
    case Job::Waiting: text = tr("Waiting"); break;
    case Job::Running:
        if (!p.framesTotal) { text = tr("Preparing"); break; }
        row.bar->setValue(int(1000 * p.framesDone / p.framesTotal));
        text = tr("%1 %, %2 fps").arg(100 * p.framesDone / p.framesTotal).arg(p.framesPerSecond, 0, 'f', p.framesPerSecond < 10 ? 1 : 0);
        if (p.framesDone == p.framesTotal) text = tr("Finishing the file");
        else if (p.secondsRemaining >= 0) text += tr(", %1 left").arg(formatTime(p.secondsRemaining, false));
        break;
    case Job::Done: {
        const auto& r = job.result;
        text = tr("%1×%2, %3 fps, %4. Took %5 with %6.").arg(r.width).arg(r.height)
            .arg(QString::number(r.frameRate, 'g', 5), formatTime(r.duration), formatTime(r.seconds, false), QString::fromStdString(r.encoder));
        color = theme::kSuccess;
        if (!r.warning.isEmpty()) { text = tr("Finished, but check the file: %1").arg(r.warning); color = theme::kWarning; }
        break;
    }
    case Job::Failed: text = job.error; color = theme::kError; break;
    case Job::Cancelled: text = tr("Cancelled"); break;
    }
    row.status->setText(text);
    row.status->setStyleSheet(QString("color: %1").arg(color.name()));
}
