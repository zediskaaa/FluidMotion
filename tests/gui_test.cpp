// Drives the real main window: every control must reach the preview or the exported file.
// Usage: gui_test <clip> <screenshot folder>
#include "EaseGraph.h"
#include "MainWindow.h"
#include "Theme.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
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
    button(w, "Curve")->click();
    button(w, "Reset")->click();
    check(button(w, "Auto")->isChecked() && !method->isVisible() && method->currentIndex() == 0 && button(w, "0.25" + times)->isChecked() && !button(w, "Curve")->isChecked() && !button(w, "Reset")->isEnabled(), "Reset brings back Auto at 0.25x");
    timeline->setKeys({});
    waitFor([&] { return !queue->isBusy(); }, 15000);
    size_t earlier = queue->jobs().size();
    auto lastAuto = queue->jobs().back().id;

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

    // Speed curve
    const auto keys = [&]() -> const std::vector<SpeedKey>& { return timeline->keys(); };
    const auto queued = [&] { button(w, "Add to queue")->click(); const auto j = queue->jobs().back(); queue->cancel(j.id); return j.settings; };
    const auto middle = [&](int part) { return timeline->partCentre(part); };
    auto* graph = w.findChild<EaseGraph*>();
    const auto preset = [&](const QString& name) { for (auto* a : w.findChildren<QAction*>()) if (a->text() == name) return a->trigger(); check(false, "preset " + name); };
    const auto click = [&](QPointF p) {
        mouse(timeline, QEvent::MouseButtonPress, p, Qt::LeftButton, Qt::LeftButton);
        mouse(timeline, QEvent::MouseButtonRelease, p, Qt::LeftButton, Qt::NoButton);
    };
    const size_t jobsBefore = queue->jobs().size();
    button(w, "Curve")->click();
    settle(100);
    check(keys().size() == 6 && timeline->selectedSpeed() == 0.25 && timeline->height() > 170, "Curve shows keyframes with a slow part in the middle, selected");
    shot(w, "5-curve");
    button(w, "0.5" + times)->click();
    check(keys()[2].speed == 0.5 && keys()[3].speed == 0.5 && keys()[0].speed == 1, "a speed button changes only the selected part");
    speedSlider->setValue(speedSlider->minimum() + 300);
    check(keys()[2].speed < 0.2 && keys()[2].speed == keys()[3].speed, QString("so does the slider: %1").arg(keys()[2].speed));
    auto was = keys();
    drag(timeline, middle(2), middle(2) + QPointF(60, 3));
    const double by = keys()[2].time - was[2].time;
    check(by > 0.05 && std::abs(keys()[1].time - was[1].time - by) < 1e-9 && std::abs(keys()[4].time - was[4].time - by) < 1e-9 && keys()[2].speed == was[2].speed && keys()[5] == was[5], "dragging it sideways moves it with its ramps");
    was = keys();
    drag(timeline, timeline->keyframePosition(3), timeline->keyframePosition(3) + QPointF(-25, -20));
    check(keys()[3].time < was[3].time && keys()[3].speed == was[3].speed && keys()[2] == was[2] && keys()[4] == was[4], "dragging a keyframe moves only that keyframe in time");
    timeline->undo();
    check(keys() == was, "undo takes back a whole drag");
    timeline->redo();
    check(!(keys() == was), "redo brings it back");
    timeline->undo();
    click(middle(1));
    check(!timeline->selectedSpeed() && !speedSlider->isEnabled() && timeline->ease() == kEaseSmooth, "a ramp can be selected");
    was = keys();
    drag(graph, graph->handlePosition(false), graph->handlePosition(false) + QPointF(30, 40));
    check(keys()[1].ease.x1 > was[1].ease.x1 && keys()[1].ease.y1 > 0.1 && keys()[1].ease.x2 == was[1].ease.x2 && keys()[3] == was[3] && !button(w, "Smooth")->isChecked(), "dragging a handle in the graph bends that part only");
    timeline->undo();
    check(keys() == was, "undo takes back the whole handle drag");
    timeline->redo();
    click(middle(1));
    shot(w, "5b-handles");
    button(w, "Sharp")->click();
    check(keys()[1].ease == kEaseSharp && keys()[3].ease == kEaseSmooth && button(w, "Sharp")->isChecked(), "an easing button shapes the selected ramp");
    timeline->clearSelection();
    button(w, "Linear")->click();
    check(keys()[1].ease == kEaseLinear && keys()[3].ease == kEaseLinear, "without a selection it shapes every part");
    was = keys();
    const QPointF on = middle(4);
    mouse(timeline, QEvent::MouseButtonDblClick, on, Qt::LeftButton, Qt::LeftButton);
    mouse(timeline, QEvent::MouseButtonRelease, on, Qt::LeftButton, Qt::NoButton);
    check(keys().size() == 7 && std::abs(keys()[5].speed - 1) < 1e-9 && button(w, QString(QChar(0x25C6)) + "  Remove keyframe")->isEnabled(), "double-click adds a keyframe there");
    button(w, QString(QChar(0x25C6)) + "  Remove keyframe")->click();
    check(keys() == was, "the button removes it again");
    button(w, "Smooth")->click();
    was = keys();
    click({ timeline->partCentre(1).x() + 9, 10 });
    button(w, QString(QChar(0x25C6)) + "  Add keyframe")->click();
    double bent = 0;
    for (int i = 0; i <= 500; ++i) { const double s = was.back().time * i / 500, v = TimeMap::speedFromKeys(was, s); bent = std::max(bent, std::abs(TimeMap::speedFromKeys(keys(), s) - v) / v); }
    check(keys().size() == 7 && bent < 0.001, QString("a keyframe inside a ramp leaves the motion as it was, off by %1").arg(bent));
    shot(w, "5d-keyframe");
    button(w, "Previous keyframe (Shift+K)")->click();
    const double wanted = keys()[1].time;
    check(waitFor([&] { return std::abs(last.sourceTime - wanted) < 0.06; }, 5000) && timeline->selectedSpeed() == 1, "the arrows go from keyframe to keyframe");
    timeline->undo();
    check(keys() == was, "undo removes the added keyframe");
    click({ timeline->partCentre(1).x() + 9, 10 });
    timeline->toggleKeyframe();
    timeline->toggleKeyframe();
    const Ease shape = was[1].ease, after = keys()[1].ease;
    check(keys().size() == was.size() && std::abs(shape.x1 - after.x1) + std::abs(shape.y1 - after.y1) + std::abs(shape.x2 - after.x2) + std::abs(shape.y2 - after.y2) < 1e-6, "adding and removing a keyframe leaves the shape as it was");

    {
        const auto job = queued().map;
        double off = 0;
        for (int i = 0; i <= 100; ++i) { const double s = job.outPoint() * i / 100; off = std::max(off, std::abs(job.speedAt(s) - TimeMap::speedFromKeys(keys(), s))); }
        check(off < 0.01 && job.speedAt(0.01) == 1, QString("the export runs at the speeds in the graph, off by %1").arg(off));
    }
    click(middle(2));
    timeline->removeSelected();
    check(std::all_of(keys().begin(), keys().end(), [](const SpeedKey& k) { return k.speed == 1; }), "Delete on the slow part brings back normal speed");
    mouse(timeline, QEvent::MouseButtonPress, { width * 0.3, 10 }, Qt::LeftButton, Qt::LeftButton);
    mouse(timeline, QEvent::MouseButtonRelease, { width * 0.3, 10 }, Qt::LeftButton, Qt::NoButton);
    button(w, "Add slow part")->click();
    const double added = timeline->selectedSpeed() == 0.25 ? keys().back().time * (0.3 * width - 14) / (width - 28) : -1;
    check(TimeMap::speedFromKeys(keys(), added) == 0.25, QString("Add slow part slows the moment at the playhead (%1 s)").arg(added));
    for (const char* name : { "Hero", "Bullet", "Montage", "Pulse", "Slow start", "Slow end" }) {
        preset(name);
        shot(w, QString("5c-") + name);
    }
    check(keys().back().speed == 0.2, "presets replace the curve");
    preset("Montage");

    // The preview must follow the curve: normal speed in one part, slow in the other.
    const auto measure = [&](double from, double seconds) {
        const double x = timeline->keyframePosition(0).x() + (timeline->keyframePosition(int(keys().size()) - 1).x() - timeline->keyframePosition(0).x()) * from / keys().back().time;
        click({ x, 10 });
        settle(300);
        const int start = shown;
        button(w, "Play (Space)")->click();
        waitFor([&] { return shown > start + 5; }, 5000);
        const double s0 = last.sourceTime;
        QElapsedTimer t;
        t.start();
        settle(int(seconds * 1000));
        const double wall = t.elapsed() / 1000.0, expected = queue->jobs().back().settings.map.outputAt(last.sourceTime) - queue->jobs().back().settings.map.outputAt(s0);
        engine->pause();
        check(std::abs(expected - wall) < 0.12 + wall * 0.05, QString("preview from %1 s: %2 s of video in %3 s, the curve says %4 s").arg(from, 0, 'f', 2).arg(last.sourceTime - s0, 0, 'f', 2).arg(wall, 0, 'f', 2).arg(expected, 0, 'f', 2));
    };
    queued();
    measure(0.02, 1.5);
    measure(keys()[2].time, 2.0);
    waitFor([&] { return !queue->isBusy(); }, 15000);
    earlier += queue->jobs().size() - jobsBefore;       // left out of the checks below
    lastAuto = queue->jobs().back().id;
    button(w, "Constant")->click();
    settle(100);
    check(speedSlider->isEnabled() && timeline->height() < 150, "Constant hides the keyframes");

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
    button(w, "Curve")->click();
    settle(100);
    shot(w, "9b-minimum-size-curve");
    w.resize(1320, 840);
    // Many keyframes close together, as in a beat edit.
    std::vector<SpeedKey> many;
    const double at[] = { 0, .098, .12, .187, .21, .227, .242, .25, .278, .293, .3, .345, .348, .379, .409, .412, .454, .457, .495, .5, .525, .545, .567 };
    const double v[] = { 1, 1, .25, .25, 1, .28, 1, .25, 1, .27, 1, .22, 1, .14, 1, .15, 1, .15, 1, .14, .25, 1, .23 };
    for (int i = 0; i < int(std::size(at)); ++i) many.push_back({ at[i] * 9.18, v[i] });
    timeline->setTrim(0, 9.18);
    timeline->setKeys(many);
    settle(100);
    click(timeline->partCentre(10));
    shot(w, "9c-many");
    for (auto* m : w.findChildren<QMenu*>()) if (m->actions().size() == 6) m->grab().save(QDir(g_shots).filePath("9d-menu.png"));

    check(failure.isEmpty(), "no preview errors " + failure);
    std::printf(g_failures ? "\n%d check(s) failed\n" : "\nAll checks passed\n", g_failures);
    return g_failures != 0;
}
