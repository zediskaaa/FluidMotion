// Drives the real main window: every control must reach the preview or the exported file.
// Usage: gui_test <clip> <screenshot folder>
#include "PartGraph.h"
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
    button(w, "Keyframes")->click();
    button(w, "Reset")->click();
    check(button(w, "Auto")->isChecked() && !method->isVisible() && method->currentIndex() == 0 && button(w, "0.25" + times)->isChecked() && !button(w, "Keyframes")->isChecked() && !button(w, "Reset")->isEnabled(), "Reset brings back Auto at 0.25x");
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
    const auto curve = [&]() -> const SpeedCurve& { return timeline->curve(); };
    const auto queued = [&] { button(w, "Add to queue")->click(); const auto j = queue->jobs().back(); queue->cancel(j.id); return j.settings; };
    auto* graph = w.findChild<PartGraph*>();
    auto* key = button(w, "Add a keyframe at the playhead (K)");
    const auto preset = [&](const QString& name) { for (auto* a : w.findChildren<QAction*>()) if (a->text() == name) return a->trigger(); check(false, "preset " + name); };
    const auto click = [&](QPointF p) {
        mouse(timeline, QEvent::MouseButtonPress, p, Qt::LeftButton, Qt::LeftButton);
        mouse(timeline, QEvent::MouseButtonRelease, p, Qt::LeftButton, Qt::NoButton);
    };
    const double total = curve().duration();
    const auto rulerAt = [&](double t) { return QPointF(14 + (width - 28) * t / total, 10); };
    const size_t jobsBefore = queue->jobs().size();
    button(w, "Keyframes")->click();
    settle(100);
    check(curve().marks().empty() && !speedSlider->isEnabled() && timeline->height() > 160, "Keyframes starts without any keyframes");
    check(std::abs(queued().map.duration() - total) < 1e-9, "and leaves the video at normal speed");
    shot(w, "5-keyframes-empty");
    button(w, "Constant")->click();

    // The way it is meant to be used: start, end, speed.
    click(rulerAt(2));
    key->click();
    settle(100);
    check(button(w, "Keyframes")->isChecked() && curve().marks().size() == 1 && timeline->keyframeAtPlayhead(), "the keyframe button places one at the playhead and opens Keyframes");
    check(!speedSlider->isEnabled(), "one keyframe alone cannot slow down the rest");
    click(rulerAt(5));
    key->click();
    check(curve().marks().size() == 2 && timeline->activePart() == 1, "after the second one, the part between them is active");
    button(w, "0.25" + times)->click();
    check(curve().parts()[0].speed == 1 && curve().parts()[1].speed == 0.25 && curve().parts()[2].speed == 1, "a speed button changes only the part between them");
    timeline->endEdit();        // as pressing the slider with the mouse does
    speedSlider->setValue(160);
    const double chosen = curve().parts()[1].speed;
    const auto map = queued().map;
    const double a = curve().marks()[0], b = curve().marks()[1];
    check(chosen < 0.09 && std::abs(map.outputAt(a) - a) < 1e-6 && std::abs(map.duration() - map.outputAt(b) - (total - b)) < 1e-6 && std::abs(map.speedAt((a + b) / 2) - chosen) < 1e-6,
          QString("the export is %1x between the keyframes and normal before and after").arg(chosen));
    shot(w, "5a-two-keyframes");
    timeline->undo();
    check(curve().parts()[1].speed == 0.25, "undo takes back the slider");
    timeline->redo();

    // The arrows beside Play
    click(rulerAt(3));
    auto* next = button(w, "Next keyframe (Ctrl+K)");
    auto* previous = button(w, "Previous keyframe (Shift+K)");
    const auto goes = [&](QAbstractButton* arrow, double to) {
        arrow->click();
        return waitFor([&] { return std::abs(last.sourceTime - to) < 0.05; }, 5000);
    };
    check(goes(next, b) && timeline->keyframeAtPlayhead() == 1, "the right arrow jumps to the next keyframe");
    check(goes(previous, a) && timeline->keyframeAtPlayhead() == 0, "the left arrow jumps to the previous keyframe");
    check(goes(previous, 0) && goes(next, a) && goes(next, b) && goes(next, total), "beyond the keyframes they go to the start and the end");
    shot(w, "5a-arrows");

    // Clicking and dragging
    click(timeline->partCentre(1));
    check(timeline->activePart() == 1 && speedSlider->isEnabled(), "clicking a part makes it active");
    auto was = curve();
    drag(timeline, timeline->partCentre(1), timeline->partCentre(1) + QPointF(60, 3));
    const double by = curve().marks()[0] - was.marks()[0];
    check(by > 0.05 && std::abs(curve().marks()[1] - was.marks()[1] - by) < 1e-9 && curve().parts() == was.parts() && timeline->activePart() == 1, "dragging the slow part moves it whole");
    timeline->undo();
    check(curve() == was, "undo takes back a whole drag");
    drag(timeline, timeline->keyframePosition(1), timeline->keyframePosition(1) + QPointF(-25, -20));
    check(curve().marks()[1] < was.marks()[1] && curve().marks()[0] == was.marks()[0] && curve().parts() == was.parts(), "dragging a keyframe moves only that one");
    timeline->undo();
    click(timeline->partCentre(1));

    // The graph of the part
    was = curve();
    drag(graph, { graph->width() / 2.0, graph->handlePosition(false).y() }, { graph->width() / 2.0, graph->handlePosition(false).y() - 50 });
    check(curve().parts()[1].speed > was.parts()[1].speed * 1.5 && curve().parts()[0].speed == 1 && curve().parts()[2].speed == 1, "dragging the line in the graph sets the speed");
    const double rampOut = curve().ramps(1).second;
    drag(graph, graph->handlePosition(false), graph->handlePosition(false) + QPointF(50, 0));
    check(curve().ramps(1).first > 0.5 && std::abs(curve().ramps(1).second - rampOut) < 1e-9, "dragging a handle makes the change more gradual");
    shot(w, "5b-graph");
    button(w, "Instant")->click();
    check(curve().ramps(1) == std::pair(0.0, 0.0) && button(w, "Instant")->isChecked(), "Instant switches at the keyframes");
    button(w, "Round")->click();
    shot(w, "5c-round");
    button(w, "Drop, then speed up")->click();
    check(curve().ramps(1).first == 0 && curve().ramps(1).second > 1, "shapes can differ at both ends");
    button(w, "Smooth")->click();
    click(timeline->partCentre(0));
    check(!button(w, "Smooth")->isEnabled() && !speedSlider->isEnabled() && speedSlider->value() == 1000, "the speed outside of the keyframes cannot be changed");

    // A shape alone is enough to slow a part down.
    click(timeline->partCentre(1));
    button(w, "1" + times)->click();
    was = curve();
    check(curve().parts()[1].speed == 1 && button(w, "Round")->isEnabled(), "shapes can be used on a part at normal speed");
    for (const char* name : { "Smooth", "Round", "Instant", "Drop, then speed up", "Slow down, then snap back" }) {
        button(w, name)->click();
        const auto made = queued().map;
        check(curve().parts()[1].speed == 0.25 && button(w, name)->isChecked() && std::abs(made.slowest() - 0.25) < 1e-6 && made.speedAt(curve().start(1) - 0.01) == 1 && made.speedAt(curve().end(1) + 0.01) == 1,
              QString("%1 applies at once: slow between the keyframes, normal outside").arg(name));
        timeline->undo();
        check(curve() == was, "and is one undo step");
    }
    button(w, "0.5" + times)->click();
    button(w, "Round")->click();
    check(curve().parts()[1].speed == 0.5, "a speed that was chosen before is kept");
    shot(w, "5d-shape");

    // Removing
    click(timeline->keyframePosition(0));
    check(timeline->keyframeAtPlayhead() == 0 && timeline->activePart() == 1, "clicking a keyframe goes there");
    key->click();
    check(curve().marks().size() == 1 && curve().parts()[0].speed == 1 && curve().parts()[1].speed == 1, "removing a keyframe never spreads slow motion");
    timeline->undo();
    click(timeline->partCentre(1));
    timeline->removeActive();
    check(curve().marks().empty(), "Delete on the slow part removes it");
    check(next->accessibleName() == "Next frame (Right)", "without keyframes the arrows step single frames again");
    mouse(timeline, QEvent::MouseButtonDblClick, timeline->partCentre(0), Qt::LeftButton, Qt::LeftButton);
    mouse(timeline, QEvent::MouseButtonRelease, timeline->partCentre(0), Qt::LeftButton, Qt::NoButton);
    check(curve().marks().size() == 1, "double-click places a keyframe");
    timeline->undo();
    click(rulerAt(3));
    button(w, "Add slow part")->click();
    check(timeline->activePart() == 1 && curve().parts()[1].speed == 0.25 && curve().start(1) < 2.9 && curve().end(1) > 3.1, "Add slow part slows the moment at the playhead");
    for (const char* name : { "Hero", "Bullet", "Montage", "Pulse", "Slow start", "Slow end" }) {
        preset(name);
        check(timeline->activePart() && curve().parts()[*timeline->activePart()].speed < 1, QString("preset %1, ready to adjust").arg(name));
        shot(w, QString("5e-") + name);
    }
    preset("Montage");

    // The preview must follow the curve: normal speed in one part, slow in the other.
    const auto measure = [&](double from, double seconds) {
        click(rulerAt(from));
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
    measure(curve().start(1) + 0.7, 2.0);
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
    button(w, "Keyframes")->click();
    settle(100);
    shot(w, "9b-minimum-size-curve");
    w.resize(1320, 840);
    // Many short slow parts, as in a beat edit
    SpeedCurve many(total);
    for (int i = 0; i < 9; ++i) {
        many.addMark(0.5 + i * 0.7);
        many.addMark(0.9 + i * 0.7);
        many.setSpeed(2 * i + 1, i % 2 ? 0.25 : 0.1);
    }
    timeline->setTrim(0, total);
    timeline->setCurve(many);
    settle(100);
    click(timeline->partCentre(5));
    shot(w, "9c-many");
    for (auto* m : w.findChildren<QMenu*>()) if (m->actions().size() == 6) m->grab().save(QDir(g_shots).filePath("9d-menu.png"));

    check(failure.isEmpty(), "no preview errors " + failure);
    std::printf(g_failures ? "\n%d check(s) failed\n" : "\nAll checks passed\n", g_failures);
    return g_failures != 0;
}
