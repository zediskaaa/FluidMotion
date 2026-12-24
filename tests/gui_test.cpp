// Drives the real main window: every control must reach the preview or the exported file.
// Usage: gui_test <clip> <screenshot folder>
#include "MainWindow.h"
#include "Theme.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QSettings>
#include <QSlider>
#include <QTemporaryDir>
#include <QThread>

#include <cstdio>

using namespace fm;

static int g_failures = 0;
static QString g_shots;

static void check(bool ok, const QString& text) {
    std::printf("%s %s\n", ok ? "  ok  " : " FAIL ", qPrintable(text));
    std::fflush(stdout);
    g_failures += !ok;
}

template <class F> static bool waitFor(F condition, int ms) {
    QElapsedTimer t;
    t.start();
    while (!condition()) {
        if (t.elapsed() > ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return true;
}
static void settle(int ms) { waitFor([] { return false; }, ms); }

static QAbstractButton* button(QWidget& w, const QString& text) {
    for (auto* b : w.findChildren<QAbstractButton*>())
        if (b->text() == text || b->accessibleName() == text) return b;
    qFatal("no button %s", qPrintable(text));
    std::abort();
}
template <class T> static T* control(QWidget& w, const QString& name) {
    for (auto* c : w.findChildren<T*>()) if (c->accessibleName() == name) return c;
    qFatal("no control %s", qPrintable(name));
    std::abort();
}
static void shot(MainWindow& w, const QString& name) {
    settle(60);
    w.grab().save(QDir(g_shots).filePath(name + ".png"));
}
static void mouse(QWidget* w, QEvent::Type type, QPointF p, Qt::MouseButton b, Qt::MouseButtons held) {
    QMouseEvent e(type, p, w->mapToGlobal(p), b, held, Qt::NoModifier);
    QApplication::sendEvent(w, &e);
}
static void drag(QWidget* w, QPointF from, QPointF to) {
    mouse(w, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    for (int i = 1; i <= 8; ++i) mouse(w, QEvent::MouseMove, from + (to - from) * i / 8.0, Qt::NoButton, Qt::LeftButton);
    mouse(w, QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
}

/// The window is on a real desktop: ignore whatever the person at the computer does.
class RealInputBlocker : public QObject {
public:
    bool eventFilter(QObject* o, QEvent* e) override {
        switch (e->type()) {
        case QEvent::MouseButtonPress: case QEvent::MouseButtonRelease: case QEvent::MouseButtonDblClick: case QEvent::MouseMove:
        case QEvent::Wheel: case QEvent::KeyPress: case QEvent::KeyRelease: case QEvent::ShortcutOverride: case QEvent::ContextMenu:
            if (e->spontaneous()) return true;
            break;
        default: break;
        }
        return QObject::eventFilter(o, e);
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (argc < 3) return 2;
    QTemporaryDir temp;
    QApplication::setOrganizationName("FluidMotionTest");
    QApplication::setApplicationName("FluidMotionTest");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.path());
    theme::apply(app);
    cv::setNumThreads(1);
    av_log_set_level(AV_LOG_FATAL);
    g_shots = argv[2];
    QDir().mkpath(g_shots);
    const QString clip = QFileInfo(argv[1]).absoluteFilePath();

    RealInputBlocker blocker;
    app.installEventFilter(&blocker);
    MainWindow w;
    w.setAttribute(Qt::WA_ShowWithoutActivating);
    w.show();
    shot(w, "1-empty");
    check(!button(w, "Export")->isEnabled(), "export is disabled without a video");

    auto* view = w.findChild<PreviewView*>();
    auto* engine = w.findChild<PreviewEngine*>();
    auto* queue = w.findChild<JobQueue*>();
    auto* timeline = w.findChild<Timeline*>();
    PreviewFrame last;
    int shown = 0;
    QString failure;
    QObject::connect(engine, &PreviewEngine::frameReady, [&](const PreviewFrame& f) { last = f; ++shown; });
    QObject::connect(engine, &PreviewEngine::failed, [&](const QString& m) { failure = m; });

    control<QLineEdit>(w, "Output folder")->setText(temp.path());
    w.openFiles({ clip });
    check(waitFor([&] { return view->hasFrame(); }, 15000), "opening a clip shows its first frame");
    settle(1500);
    shot(w, "2-loaded");

    // Scrubbing
    const double width = timeline->width();
    int before = shown;
    mouse(timeline, QEvent::MouseButtonPress, { width * 0.4, 10 }, Qt::LeftButton, Qt::LeftButton);
    mouse(timeline, QEvent::MouseButtonRelease, { width * 0.4, 10 }, Qt::LeftButton, Qt::NoButton);
    check(waitFor([&] { return shown > before; }, 5000), "clicking the timeline shows that frame");
    const double clicked = last.sourceTime;
    before = shown;
    button(w, "Next frame (Right)")->click();
    check(waitFor([&] { return shown > before; }, 5000) && last.sourceTime > clicked, "stepping advances by one output frame");
    int synthesised = last.processed != last.original;
    for (int i = 0; i < 2; ++i) {
        before = shown;
        button(w, "Next frame (Right)")->click();
        waitFor([&] { return shown > before; }, 5000);
        synthesised += last.processed != last.original;
    }
    check(synthesised >= 2, "stepped frames are interpolated, not source frames");
    button(w, "Wipe")->click();
    shot(w, "3-wipe");
    button(w, "Side by side")->click();
    shot(w, "4-side-by-side");
    button(w, "Processed")->click();

    // Auto, speed buttons and reset
    auto* speedSlider = control<QSlider>(w, "Playback speed");
    auto* method = control<QComboBox>(w, "Interpolation method");
    const QString times(QChar(0x00D7));
    check(button(w, "Auto")->isChecked() && !method->isVisible() && control<QComboBox>(w, "Audio")->isVisible(), "starts in Auto with the details hidden");
    check(!button(w, "Reset")->isEnabled(), "nothing to reset at first");
    for (const auto& [label, value] : { std::pair("0.5", 0.5), std::pair("0.1", 0.1), std::pair("0.25", 0.25) }) {
        button(w, label + times)->click();
        button(w, "Add to queue")->click();
        const auto auto_ = queue->jobs().back();
        queue->cancel(auto_.id);
        check(std::abs(auto_.settings.map.speedAt(0.1) - value) < 1e-6 && button(w, label + times)->isChecked(), QString("the %1 button sets that speed").arg(label));
        check(auto_.settings.fps.num == 60 && auto_.settings.interpolation.mode == InterpolationMode::OpticalFlow && auto_.settings.interpolation.quality == Quality::Balanced && auto_.settings.output.endsWith(".mp4"), "Auto decides about the export");
    }
    speedSlider->setValue(400);
    check(!button(w, "0.5" + times)->isChecked() && !button(w, "0.25" + times)->isChecked() && !button(w, "0.1" + times)->isChecked(), "no button is lit for a speed in between");
    const auto notice = [&] { auto* l = w.findChild<QLabel*>("notice"); return l->isVisible() ? l->text() : QString(); };
    check(notice().isEmpty(), "no warning at a sensible speed");
    speedSlider->setValue(0);
    check(notice().contains("1.5 real frames"), "warns when few real frames are left: " + notice());
    shot(w, "5a-few-frames");
    button(w, "Customize")->click();
    check(method->isVisible(), "Customize shows the details");
    method->setCurrentIndex(3);
    button(w, "Speed ramp")->click();
    button(w, "Reset")->click();
    check(button(w, "Auto")->isChecked() && !method->isVisible() && method->currentIndex() == 0 && button(w, "0.25" + times)->isChecked() && !button(w, "Speed ramp")->isChecked() && !button(w, "Reset")->isEnabled(), "Reset brings back Auto at 0.25x");
    timeline->setKeys({});
    waitFor([&] { return !queue->isBusy(); }, 15000);
    const size_t earlier = queue->jobs().size();
    const auto lastAuto = queue->jobs().back().id;

    // Playback speed and pacing
    for (const auto& [label, slider] : { std::pair("0.20x", 463), std::pair("1.00x", 1000) }) {
        control<QSlider>(w, "Playback speed")->setValue(slider);
        const double speed = slider == 1000 ? 1.0 : 0.2;
        settle(300);
        mouse(timeline, QEvent::MouseButtonPress, { 20, 10 }, Qt::LeftButton, Qt::LeftButton);
        mouse(timeline, QEvent::MouseButtonRelease, { 20, 10 }, Qt::LeftButton, Qt::NoButton);
        settle(300);
        before = shown;
        button(w, "Play (Space)")->click();
        waitFor([&] { return shown > before + 5; }, 5000);
        if (slider != 1000) settle(2500);     // on a busy computer the rate adapts first
        const double s0 = last.sourceTime;
        const int f0 = shown;
        QElapsedTimer t;
        t.start();
        settle(slider == 1000 ? 1500 : 3000);
        const double wall = t.elapsed() / 1000.0, rate = (last.sourceTime - s0) / wall, fps = (shown - f0) / wall;
        check(std::abs(rate - speed) < speed * 0.12 && fps > 22, QString("%1 preview plays at %2 of real time, %3 fps shown").arg(label).arg(rate, 0, 'f', 3).arg(fps, 0, 'f', 1));
        engine->pause();
    }

    // Speed ramp
    button(w, "Speed ramp")->click();
    settle(100);
    check(timeline->keys().size() == 4, "enabling the ramp creates an editable curve");
    const auto keysBefore = timeline->keys();
    mouse(timeline, QEvent::MouseButtonDblClick, { width * 0.5, 60 }, Qt::LeftButton, Qt::LeftButton);
    mouse(timeline, QEvent::MouseButtonRelease, { width * 0.5, 60 }, Qt::LeftButton, Qt::NoButton);
    check(timeline->keys().size() == 5, "double-click adds a speed point");
    shot(w, "5-ramp");
    const auto dragged = timeline->keys()[2];
    const QPointF at(width * 0.5, 60);
    drag(timeline, at, at + QPointF(20, 25));
    std::printf("       key %.3f s %.2fx -> %.3f s %.2fx\n", dragged.time, dragged.speed, timeline->keys()[2].time, timeline->keys()[2].speed);
    check(timeline->keys().size() == 5 && timeline->keys()[2].time > dragged.time && timeline->keys()[2].speed < dragged.speed, "dragging a speed point moves it");
    timeline->removeSelectedKey();
    check(timeline->keys().size() == 4, "removing a speed point works");
    button(w, "Speed ramp")->click();

    // Trim by dragging the handles, then export with every setting changed
    drag(timeline, { 10, 70 }, { 14 + (width - 28) * 0.25, 70 });
    drag(timeline, { width - 10, 70 }, { 14 + (width - 28) * 0.5, 70 });
    control<QSlider>(w, "Playback speed")->setValue(769);   // 0.50x
    button(w, "Customize")->click();
    method->setCurrentIndex(1);
    button(w, "Fast")->click();
    control<QSlider>(w, "Artifact reduction")->setValue(85);
    control<QComboBox>(w, "Frame rate")->setCurrentText("59.94");
    auto* resolution = control<QComboBox>(w, "Resolution");
    resolution->setCurrentIndex(resolution->count() - 1);
    control<QComboBox>(w, "Format")->setCurrentIndex(3);
    control<QComboBox>(w, "Audio")->setCurrentIndex(1);
    control<QSlider>(w, "Encoding quality")->setValue(60);
    button(w, "Advanced")->click();
    control<QComboBox>(w, "Encoder")->setCurrentIndex(1);
    control<QComboBox>(w, "Encoding")->setCurrentIndex(0);
    control<QSlider>(w, "Scene sensitivity")->setValue(70);
    button(w, "Decode on the GPU")->click();
    settle(400);
    shot(w, "6-settings");
    button(w, "Add to queue")->click();
    const auto job = queue->jobs().back().settings;
    const double duration = job.map.outPoint() / 0.5;
    std::printf("       trim %.3f..%.3f of %.3f s\n", job.map.inPoint(), job.map.outPoint(), duration);
    check(std::abs(job.map.inPoint() / duration - 0.25) < 0.01 && std::abs(job.map.outPoint() / duration - 0.5) < 0.01, "trim handles reach the export");
    check(std::abs(job.map.speedAt(job.map.inPoint()) - 0.5) < 0.011, "speed reaches the export");
    check(job.interpolation.mode == InterpolationMode::MotionCompensated && job.interpolation.quality == Quality::Fast && job.interpolation.artifactReduction == 85 && job.interpolation.sceneSensitivity == 70, "interpolation settings reach the export");
    check(job.fps.num == 60000 && job.fps.den == 1001 && job.height == 480, "frame rate and resolution reach the export");
    check(job.encoder.codec == VideoCodec::Hevc && job.encoder.choice == EncoderChoice::Software && job.encoder.speed == EncodeSpeed::Fast && job.encoder.quality == 60 && job.output.endsWith(".mkv"), "encoder settings reach the export");
    check(job.audio == AudioMode::NaturalPitch && !job.hardwareDecoding, "audio and decoding settings reach the export");

    // Queue
    control<QComboBox>(w, "Format")->setCurrentIndex(0);
    button(w, "Export")->click();
    bool sawProgress = false, shotTaken = false;
    const bool done = waitFor([&] {
        for (const auto& j : queue->jobs()) if (j.state == Job::Running && j.progress.framesDone > 5 && j.progress.framesPerSecond > 0) sawProgress = true;
        if (sawProgress && !shotTaken) { shotTaken = true; w.grab().save(QDir(g_shots).filePath("7-exporting.png")); }
        return !queue->isBusy();
    }, 60000);
    check(done && sawProgress, "both exports ran and reported measured progress");
    for (const auto& j : queue->jobs())
        if (j.id > lastAuto) check(j.state == Job::Done && j.result.warning.isEmpty() && QFileInfo::exists(j.settings.output),
              QString("%1: %2 s at %3 fps, %4 px high %5%6").arg(QFileInfo(j.settings.output).fileName()).arg(j.result.duration, 0, 'f', 2).arg(j.result.frameRate, 0, 'f', 2).arg(j.result.height).arg(j.error, j.result.warning));

    // Batch and cancel
    w.openFiles({ clip, clip });
    check(waitFor([&] { return queue->jobs().size() == earlier + 4; }, 10000), "opening several files queues them as a batch");
    for (const auto& j : queue->jobs()) if (j.state != Job::Done) queue->cancel(j.id);
    check(waitFor([&] { return !queue->isBusy(); }, 15000), "batch jobs can be cancelled");
    check(QDir(temp.path()).entryList({ "*.partial.*" }).isEmpty(), "no temporary files remain");
    shot(w, "8-queue");
    w.resize(860, 560);
    button(w, "Settings")->click();
    shot(w, "9-minimum-size");
    check(failure.isEmpty(), "no preview errors " + failure);
    std::printf(g_failures ? "\n%d check(s) failed\n" : "\nAll checks passed\n", g_failures);
    return g_failures != 0;
}
