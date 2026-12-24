#include "MainWindow.h"
#include "PartGraph.h"
#include "QueueView.h"
#include "Theme.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QDoubleValidator>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QSlider>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>

#include "AutoSettings.h"

#include <dwmapi.h>

#include <cmath>

using namespace fm;

namespace {

const char* kVideoFilter = "Video files (*.mp4 *.mov *.mkv *.avi *.webm *.m4v *.ts *.mts *.m2ts *.wmv *.flv *.mpg *.mpeg *.3gp *.mxf *.gif);;All files (*)";

QLabel* sectionLabel(const QString& text) {
    auto* l = new QLabel(text);
    l->setObjectName("section");
    return l;
}

QLabel* mutedLabel(const QString& text = {}) {
    auto* l = new QLabel(text);
    l->setObjectName("muted");
    return l;
}

QToolButton* iconButton(theme::Glyph glyph, const QString& tip) {
    auto* b = new QToolButton;
    b->setObjectName("flat");
    b->setIcon(theme::icon(glyph));
    b->setIconSize({ 16, 16 });
    b->setToolTip(tip);
    b->setAccessibleName(tip);
    b->setFocusPolicy(Qt::TabFocus);
    return b;
}

/// A row of joined, mutually exclusive buttons.
QWidget* segments(QButtonGroup* group, const QStringList& labels, int checked) {
    auto* w = new QWidget;
    auto* row = new QHBoxLayout(w);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(0);
    for (int i = 0; i < labels.size(); ++i) {
        auto* b = new QPushButton(labels[i]);
        b->setCheckable(true);
        b->setChecked(i == checked);
        b->setProperty("segment", true);
        b->setProperty("first", i == 0);
        b->setProperty("last", i == labels.size() - 1);
        b->setFocusPolicy(Qt::TabFocus);
        group->addButton(b, i);
        row->addWidget(b);
    }
    return w;
}

QSlider* slider(int lo, int hi, int value, const QString& name) {
    auto* s = new QSlider(Qt::Horizontal);
    s->setRange(lo, hi);
    s->setValue(value);
    s->setAccessibleName(name);
    return s;
}

/// Wheel events over a closed combo box or slider should scroll the panel, not change settings.
class WheelGuard : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject* o, QEvent* e) override {
        if (e->type() != QEvent::Wheel) return QObject::eventFilter(o, e);
        e->ignore();
        return true;
    }
};

// The speed slider is logarithmic: 0..1000 covers 0.05x to 1.0x.
double speedFromSlider(int v) {
    const double raw = TimeMap::kMinSpeed * std::pow(TimeMap::kMaxSpeed / TimeMap::kMinSpeed, v / 1000.0);
    return std::clamp(std::round(raw * 100) / 100, TimeMap::kMinSpeed, TimeMap::kMaxSpeed);
}
int sliderFromSpeed(double s) {
    return int(std::lround(1000 * std::log(s / TimeMap::kMinSpeed) / std::log(TimeMap::kMaxSpeed / TimeMap::kMinSpeed)));
}

constexpr double kPresets[] = { 1.0, 0.5, 0.25, 0.1 };
constexpr double kDefaultSpeed = 0.25;

/// How slow motion comes and goes: ramps as fractions of the part, or the default for new parts.
struct Shape { const char* name; double in, out; };
constexpr Shape kShapes[] = { { "Smooth", -1, -1 }, { "Round", 0.5, 0.5 }, { "Instant", 0, 0 }, { "Drop, then speed up", 0, 0.75 }, { "Slow down, then snap back", 0.75, 0 } };

std::pair<double, double> shapeRamps(const Shape& shape, double length) {
    if (shape.in < 0) return { std::min(0.3, length / 4), std::min(0.3, length / 4) };
    return { shape.in * length, shape.out * length };
}

/// An arrow with a small keyframe where it points to.
QIcon jumpIcon(bool forward) {
    QIcon result;
    for (const auto& [mode, color] : { std::pair(QIcon::Normal, theme::kText), std::pair(QIcon::Disabled, QColor(0x55, 0x54, 0x60)) }) {
        QPixmap pixmap(48, 48);
        pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(3, 3);
        if (!forward) {
            p.translate(16, 0);
            p.scale(-1, 1);
        }
        p.setPen(QPen(color, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(QPolygonF{ { 1.5, 2.5 }, { 7, 8 }, { 1.5, 13.5 } });
        p.setBrush(color);
        p.drawPolygon(QPolygonF{ { 12, 5 }, { 15, 8 }, { 12, 11 }, { 9, 8 } });
        p.end();
        result.addPixmap(pixmap, mode);
    }
    return result;
}

QIcon keyframeIcon(bool add) {
    QIcon result;
    for (const auto& [mode, color] : { std::pair(QIcon::Normal, add ? theme::kText : theme::kWarning), std::pair(QIcon::Disabled, QColor(0x55, 0x54, 0x60)) }) {
        QPixmap pixmap(66, 48);     // 22 x 16, sharp up to 300 % scaling
        pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(3, 3);
        p.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(add ? QBrush(Qt::NoBrush) : QBrush(color));
        p.drawPolygon(QPolygonF{ { 8, 2 }, { 14, 8 }, { 8, 14 }, { 2, 8 } });
        p.drawLine(QPointF(16, 4), QPointF(21, 4));
        if (add) p.drawLine(QPointF(18.5, 1.5), QPointF(18.5, 6.5));
        p.end();
        result.addPixmap(pixmap, mode);
    }
    return result;
}

/// A small picture of a function from 0..1 to 0..1.
template <class F> QIcon curveIcon(QSize size, F value) {
    QPixmap pixmap(size * 3);   // sharp up to 300 % scaling
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(3, 3);
    QPainterPath path;
    const int steps = size.width() * 2;
    for (int i = 0; i <= steps; ++i) {
        const double x = double(i) / steps;
        const QPointF pt(2 + x * (size.width() - 4), size.height() - 2 - value(x) * (size.height() - 4));
        i ? path.lineTo(pt) : path.moveTo(pt);
    }
    p.setPen(QPen(theme::kAccent, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(path);
    return QIcon(pixmap);
}

struct Format { const char* label; VideoCodec codec; const char* extension; };
const Format kFormats[] = {
    { "MP4, H.264", VideoCodec::H264, "mp4" }, { "MP4, HEVC", VideoCodec::Hevc, "mp4" },
    { "MKV, H.264", VideoCodec::H264, "mkv" }, { "MKV, HEVC", VideoCodec::Hevc, "mkv" }, { "MOV, ProRes 422", VideoCodec::ProRes, "mov" },
};

} // namespace

MainWindow::MainWindow() {
    setWindowTitle("FluidMotion");
    setAcceptDrops(true);
    resize(1320, 840);
    setMinimumSize(860, 560);

    m_engine = new PreviewEngine(this);
    m_queue = new JobQueue(this);
    m_refresh = new QTimer(this);
    m_refresh->setSingleShot(true);
    m_refresh->setInterval(30);

    auto* root = new QWidget;
    auto* column = new QVBoxLayout(root);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    column->addWidget(buildHeader());
    auto* body = new QHBoxLayout;
    body->setSpacing(0);
    auto* left = new QVBoxLayout;
    left->setSpacing(0);
    m_view = new PreviewView;
    m_view->setMessage(tr("Drop a video here"), tr("or press Ctrl+O to choose one. Drop several to render them as a batch."));
    left->addWidget(m_view, 1);
    m_transport = buildTransport();
    left->addWidget(m_transport);
    m_timeline = new Timeline;
    left->addWidget(m_timeline);
    body->addLayout(left, 1);
    body->addWidget(buildSidebar());
    column->addLayout(body, 1);
    setCentralWidget(root);
    buildShortcuts();

    connect(m_engine, &PreviewEngine::frameReady, this, [this](const PreviewFrame& frame) {
        if (m_info.path.isEmpty()) return;
        m_view->setFrame(frame);
        if (!m_engine->isPlaying()) return;
        m_position = frame.sourceTime;
        m_timeline->setPosition(m_position);
        updateSummary();
    });
    connect(m_engine, &PreviewEngine::playingChanged, this, [this](bool playing) {
        m_playButton->setIcon(theme::icon(playing ? theme::Pause : theme::Play));
        m_playButton->setToolTip(playing ? tr("Pause (Space)") : tr("Play (Space)"));
    });
    connect(m_engine, &PreviewEngine::reachedEnd, this, [this] { seekTo(m_in); });
    connect(m_engine, &PreviewEngine::failed, this, [this](const QString& message) { showError(tr("The preview stopped"), message); });
    connect(m_view, &PreviewView::clicked, this, [this] { m_info.path.isEmpty() ? openFiles(QFileDialog::getOpenFileNames(this, tr("Open video"), {}, tr(kVideoFilter))) : togglePlay(); });
    connect(m_timeline, &Timeline::seekRequested, this, &MainWindow::seekTo);
    connect(m_timeline, &Timeline::trimChanged, this, [this](double in, double out) { m_in = in; m_out = out; settingsEdited(); });
    connect(m_timeline, &Timeline::keysChanged, this, &MainWindow::settingsEdited);
    connect(m_refresh, &QTimer::timeout, this, [this] { if (!m_engine->isPlaying()) m_engine->showFrame(m_position); });
    connect(m_queue, &JobQueue::listChanged, this, &MainWindow::updateQueueTab);
    connect(m_queue, &JobQueue::jobChanged, this, &MainWindow::updateQueueTab);

    restoreSettings();
    updateResolutions();
    settingsEdited();
    m_view->setFocusPolicy(Qt::ClickFocus);
    m_view->setFocus();
    m_transport->setEnabled(false);
    probeHardware();
}

MainWindow::~MainWindow() = default;

// ---------------------------------------------------------------- construction

QWidget* MainWindow::buildHeader() {
    auto* header = new QWidget;
    header->setObjectName("header");
    header->setAttribute(Qt::WA_StyledBackground);
    auto* row = new QHBoxLayout(header);
    row->setContentsMargins(16, 8, 16, 8);
    row->setSpacing(10);
    auto* brand = new QLabel("FluidMotion");
    brand->setObjectName("brand");
    row->addWidget(brand);
    row->addSpacing(8);
    auto* open = new QPushButton(theme::icon(theme::OpenFile), tr("Open"));
    open->setToolTip(tr("Open a video (Ctrl+O)"));
    auto* batch = new QPushButton(theme::icon(theme::Batch), tr("Batch"));
    batch->setToolTip(tr("Queue several videos with the current settings"));
    for (auto* b : { open, batch }) { b->setFocusPolicy(Qt::TabFocus); row->addWidget(b); }
    connect(open, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, tr("Open video"), QFileInfo(m_info.path).path(), tr(kVideoFilter));
        if (!f.isEmpty()) openFile(f);
    });
    connect(batch, &QPushButton::clicked, this, [this] {
        const auto files = QFileDialog::getOpenFileNames(this, tr("Add videos to the queue"), QFileInfo(m_info.path).path(), tr(kVideoFilter));
        if (!files.isEmpty()) queueBatch(files);
    });
    row->addSpacing(8);
    m_fileLabel = mutedLabel();
    m_fileLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    row->addWidget(m_fileLabel, 1);
    m_viewModes = new QButtonGroup(this);
    row->addWidget(segments(m_viewModes, { tr("Processed"), tr("Wipe"), tr("Side by side"), tr("Original") }, 0));
    connect(m_viewModes, &QButtonGroup::idClicked, this, [this](int id) { m_view->setMode(PreviewView::Mode(id)); });
    return header;
}

QWidget* MainWindow::buildTransport() {
    auto* bar = new QWidget;
    bar->setObjectName("transport");
    bar->setAttribute(Qt::WA_StyledBackground);
    auto* row = new QHBoxLayout(bar);
    row->setContentsMargins(14, 8, 14, 4);
    row->setSpacing(4);
    m_backButton = iconButton(theme::StepBack, tr("Previous frame (Left)"));
    m_playButton = iconButton(theme::Play, tr("Play (Space)"));
    m_forwardButton = iconButton(theme::StepForward, tr("Next frame (Right)"));
    m_muteButton = iconButton(theme::Volume, tr("Mute preview (M)"));
    m_muteButton->setCheckable(true);
    m_keyframe = iconButton(theme::Play, tr("Add a keyframe at the playhead (K)"));
    m_keyframe->setIconSize({ 22, 16 });
    m_timeLabel = mutedLabel();
    for (auto* b : { m_backButton, m_playButton, m_forwardButton, m_muteButton, m_keyframe }) row->addWidget(b);
    row->addSpacing(8);
    row->addWidget(m_timeLabel);
    row->addStretch();
    auto* in = new QPushButton(tr("Set start"));
    in->setToolTip(tr("Trim start at the playhead (I)"));
    auto* out = new QPushButton(tr("Set end"));
    out->setToolTip(tr("Trim end at the playhead (O)"));
    for (auto* b : { in, out }) { b->setObjectName("flat"); b->setFocusPolicy(Qt::TabFocus); row->addWidget(b); }
    connect(in, &QPushButton::clicked, this, [this] { setTrimPoint(true); });
    connect(out, &QPushButton::clicked, this, [this] { setTrimPoint(false); });
    connect(m_playButton, &QToolButton::clicked, this, &MainWindow::togglePlay);
    connect(m_backButton, &QToolButton::clicked, this, [this] { jumps() ? m_timeline->stepKeyframe(-1) : stepFrames(-1); });
    connect(m_forwardButton, &QToolButton::clicked, this, [this] { jumps() ? m_timeline->stepKeyframe(1) : stepFrames(1); });
    connect(m_muteButton, &QToolButton::toggled, this, [this](bool on) {
        m_engine->setMuted(on);
        m_muteButton->setIcon(theme::icon(on ? theme::Muted : theme::Volume));
    });
    return bar;
}

QWidget* MainWindow::buildSettingsPage() {
    auto* page = new QWidget;
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(16, 14, 16, 16);
    v->setSpacing(8);

    // Speed
    auto* speedRow = new QHBoxLayout;
    m_speedLabel = new QLabel;
    m_speedLabel->setObjectName("speedValue");
    speedRow->addWidget(m_speedLabel);
    speedRow->addStretch();
    m_speedMode = new QButtonGroup(this);
    m_speedModeRow = segments(m_speedMode, { tr("Constant"), tr("Keyframes") }, 0);
    m_speedMode->button(1)->setToolTip(tr("Slow motion between keyframes, normal speed everywhere else"));
    speedRow->addWidget(m_speedModeRow, 0, Qt::AlignVCenter);
    v->addLayout(speedRow);
    m_speed = slider(0, 1000, sliderFromSpeed(kDefaultSpeed), tr("Playback speed"));
    m_speed->setSingleStep(10);
    v->addWidget(m_speed);
    m_presets = new QButtonGroup(this);
    QStringList speeds;
    for (const double p : kPresets) speeds << QString::number(p) + QChar(0x00D7);
    v->addWidget(segments(m_presets, speeds, 2));

    // Speed curve
    m_curvePanel = new QWidget;
    auto* curve = new QVBoxLayout(m_curvePanel);
    curve->setContentsMargins(0, 4, 0, 4);
    curve->setSpacing(8);
    m_graph = new PartGraph;
    curve->addWidget(m_graph);
    m_shape = new QButtonGroup(this);
    m_shapeRow = segments(m_shape, { "", "", "", "", "" }, 0);
    for (int i = 0; i < int(std::size(kShapes)); ++i) {
        auto* b = m_shape->button(i);
        const auto [in, out] = i == 0 ? std::pair(0.3, 0.3) : shapeRamps(kShapes[i], 1);
        SpeedCurve sample(3);
        sample.addMark(1);
        sample.addMark(2);
        sample.setSpeed(1, 0.1);
        sample.setRamps(1, in, out);
        const auto keys = sample.keys();
        b->setIcon(curveIcon({ 26, 14 }, [&](double x) { return 1 + std::log10(TimeMap::speedFromKeys(keys, 0.8 + 1.4 * x)); }));
        b->setIconSize({ 26, 14 });
        b->setToolTip(tr(kShapes[i].name));
        b->setAccessibleName(tr(kShapes[i].name));
    }
    curve->addWidget(m_shapeRow);
    auto* startRow = new QHBoxLayout;
    m_addSlow = new QPushButton(tr("Add slow part"));
    m_addSlow->setToolTip(tr("Slow motion at the playhead (S)"));
    m_addSlow->setFocusPolicy(Qt::TabFocus);
    auto* presets = new QPushButton(tr("Presets"));
    presets->setFocusPolicy(Qt::TabFocus);
    auto* menu = new QMenu(presets);
    menu->setToolTipsVisible(true);
    const QString presetNames[] = { tr("Hero"), tr("Bullet"), tr("Montage"), tr("Pulse"), tr("Slow start"), tr("Slow end") };
    const QString presetTips[] = { tr("One slow part in the middle"), tr("A sudden, very slow moment"), tr("Two slow parts"),
                                   tr("Three short dips"), tr("Slow, then normal"), tr("Normal, then slow") };
    for (int i = 0; i < kSpeedPresets; ++i) {
        const auto keys = SpeedCurve::preset(SpeedPreset(i), 10, 0, 10).keys();
        auto* action = menu->addAction(curveIcon({ 48, 20 }, [&](double x) { return 1 + std::log(TimeMap::speedFromKeys(keys, 10 * x)) / std::log(10.0); }), presetNames[i]);
        action->setToolTip(presetTips[i]);
        connect(action, &QAction::triggered, this, [this, i] { m_timeline->applyPreset(SpeedPreset(i)); });
    }
    presets->setMenu(menu);
    startRow->addWidget(m_addSlow, 1);
    startRow->addWidget(presets, 1);
    curve->addLayout(startRow);
    v->addWidget(m_curvePanel);
    m_summary = mutedLabel();
    v->addWidget(m_summary);
    m_fewFrames = new QLabel;
    m_fewFrames->setObjectName("notice");
    m_fewFrames->setWordWrap(true);
    v->addWidget(m_fewFrames);
    v->addSpacing(8);

    // Who decides about the rest
    auto* controlRow = new QHBoxLayout;
    m_control = new QButtonGroup(this);
    controlRow->addWidget(segments(m_control, { tr("Auto"), tr("Customize") }, 0));
    controlRow->addStretch();
    m_reset = new QPushButton(tr("Reset"));
    m_reset->setObjectName("flat");
    m_reset->setFocusPolicy(Qt::TabFocus);
    m_reset->setToolTip(tr("Back to Auto at %1. Keeps trim, audio and output folder.").arg(formatSpeed(kDefaultSpeed)));
    controlRow->addWidget(m_reset);
    v->addLayout(controlRow);
    m_autoNote = mutedLabel();
    m_autoNote->setWordWrap(true);
    v->addWidget(m_autoNote);

    auto* outer = v;
    m_custom = new QWidget;
    v = new QVBoxLayout(m_custom);
    v->setContentsMargins(0, 8, 0, 0);
    v->setSpacing(8);

    // Interpolation
    v->addWidget(sectionLabel(tr("Interpolation")));
    m_mode = new QComboBox;
    m_mode->addItems({ tr("Optical flow"), tr("Motion compensated"), tr("Frame blending"), tr("Frame repetition") });
    m_mode->setItemData(0, tr("Dense motion per pixel. Smoothest."), Qt::ToolTipRole);
    m_mode->setItemData(1, tr("Block matching. Firmer on rigid motion and pans."), Qt::ToolTipRole);
    m_mode->setItemData(2, tr("Crossfades neighbouring frames. Very fast."), Qt::ToolTipRole);
    m_mode->setItemData(3, tr("Holds each frame. No new frames are made."), Qt::ToolTipRole);
    m_mode->setAccessibleName(tr("Interpolation method"));
    v->addWidget(m_mode);
    m_interpolationOptions = new QWidget;
    auto* o = new QVBoxLayout(m_interpolationOptions);
    o->setContentsMargins(0, 0, 0, 0);
    o->setSpacing(8);
    m_quality = new QButtonGroup(this);
    o->addWidget(segments(m_quality, { tr("Fast"), tr("Balanced"), tr("High") }, 1));
    auto* artifactRow = new QHBoxLayout;
    artifactRow->addWidget(new QLabel(tr("Artifact reduction")));
    artifactRow->addStretch();
    m_artifactsValue = mutedLabel();
    artifactRow->addWidget(m_artifactsValue);
    o->addLayout(artifactRow);
    m_artifacts = slider(0, 100, 60, tr("Artifact reduction"));
    m_artifacts->setToolTip(tr("Suppresses ghosting around moving edges and keeps captions still"));
    o->addWidget(m_artifacts);
    v->addWidget(m_interpolationOptions);
    m_scene = new QCheckBox(tr("Detect scene changes"));
    m_scene->setChecked(true);
    m_scene->setToolTip(tr("Never blends across a cut"));
    v->addWidget(m_scene);
    v->addSpacing(12);

    // Output
    v->addWidget(sectionLabel(tr("Output")));
    auto* grid = new QGridLayout;
    grid->setVerticalSpacing(8);
    grid->setHorizontalSpacing(12);
    grid->setColumnStretch(1, 1);
    int r = 0;
    const auto addRow = [&](QGridLayout* g, const QString& text, QWidget* w) {
        auto* l = new QLabel(text);
        l->setBuddy(w);
        w->setAccessibleName(text);
        g->addWidget(l, r, 0);
        g->addWidget(w, r++, 1);
    };
    m_fps = new QComboBox;
    m_fps->setEditable(true);
    m_fps->addItems({ "23.976", "24", "25", "29.97", "30", "50", "59.94", "60", "120", "240" });
    m_fps->setCurrentText("60");
    m_fps->setInsertPolicy(QComboBox::NoInsert);
    m_fps->setToolTip(tr("Choose a rate or type one from 1 to 480"));
    addRow(grid, tr("Frame rate"), m_fps);
    m_resolution = new QComboBox;
    addRow(grid, tr("Resolution"), m_resolution);
    m_format = new QComboBox;
    for (const auto& f : kFormats) m_format->addItem(f.label);
    addRow(grid, tr("Format"), m_format);
    v->addLayout(grid);
    auto* qualityRow = new QHBoxLayout;
    qualityRow->addWidget(new QLabel(tr("Quality")));
    qualityRow->addStretch();
    m_qualityValue = mutedLabel();
    qualityRow->addWidget(m_qualityValue);
    v->addLayout(qualityRow);
    m_encodeQuality = slider(20, 100, 80, tr("Encoding quality"));
    v->addWidget(m_encodeQuality);
    v = outer;
    v->addWidget(m_custom);

    // Only the user knows whether sound is wanted, so this stays visible in Auto.
    auto* audioGrid = new QGridLayout;
    audioGrid->setHorizontalSpacing(12);
    audioGrid->setColumnStretch(1, 1);
    audioGrid->setColumnMinimumWidth(0, fontMetrics().horizontalAdvance(tr("Resolution")) + 2);
    m_audio = new QComboBox;
    m_audio->addItems({ tr("Keep pitch"), tr("Lower pitch"), tr("No audio") });
    addRow(audioGrid, tr("Audio"), m_audio);
    v->addLayout(audioGrid);
    v->addSpacing(4);

    // Advanced
    m_customAdvanced = new QWidget;
    v = new QVBoxLayout(m_customAdvanced);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(8);
    auto* disclosure = new QPushButton(theme::icon(theme::ChevronRight, theme::kMuted, 10), tr("Advanced"));
    disclosure->setObjectName("disclosure");
    disclosure->setCheckable(true);
    disclosure->setIconSize({ 10, 10 });
    v->addWidget(disclosure);
    m_advanced = new QWidget;
    auto* a = new QVBoxLayout(m_advanced);
    a->setContentsMargins(0, 0, 0, 0);
    a->setSpacing(8);
    auto* advancedGrid = new QGridLayout;
    advancedGrid->setVerticalSpacing(8);
    advancedGrid->setHorizontalSpacing(12);
    advancedGrid->setColumnStretch(1, 1);
    r = 0;
    m_encoder = new QComboBox;
    m_encoder->addItems({ tr("Automatic"), tr("CPU"), tr("GPU") });
    addRow(advancedGrid, tr("Encoder"), m_encoder);
    m_encodeSpeed = new QComboBox;
    m_encodeSpeed->addItems({ tr("Faster"), tr("Balanced"), tr("Smaller files") });
    m_encodeSpeed->setCurrentIndex(1);
    addRow(advancedGrid, tr("Encoding"), m_encodeSpeed);
    m_sceneSensitivity = slider(0, 100, 50, tr("Scene sensitivity"));
    m_sceneSensitivity->setToolTip(tr("Higher finds more scene changes"));
    addRow(advancedGrid, tr("Scene sensitivity"), m_sceneSensitivity);
    a->addLayout(advancedGrid);
    m_gpuDecode = new QCheckBox(tr("Decode on the GPU"));
    m_gpuDecode->setChecked(true);
    m_gpuDecode->setToolTip(tr("For exports, and for previews of videos above 1080p"));
    a->addWidget(m_gpuDecode);
    m_gpuFlow = new QCheckBox(tr("Optical flow on the GPU"));
    m_gpuFlow->setToolTip(tr("Uses OpenCL. Worth trying with a dedicated graphics card."));
    a->addWidget(m_gpuFlow);
    m_encoderNote = mutedLabel();
    m_encoderNote->setWordWrap(true);
    a->addWidget(m_encoderNote);
    m_advanced->hide();
    v->addWidget(m_advanced);
    v = outer;
    v->addWidget(m_customAdvanced);
    v->addStretch();
    connect(disclosure, &QPushButton::toggled, this, [this, disclosure](bool on) {
        m_advanced->setVisible(on);
        disclosure->setIcon(theme::icon(on ? theme::ChevronDown : theme::ChevronRight, theme::kMuted, 10));
    });

    auto* guard = new WheelGuard(this);
    for (auto* w : std::initializer_list<QWidget*>{ m_mode, m_fps, m_resolution, m_format, m_audio, m_encoder, m_encodeSpeed,
                                                    m_speed, m_artifacts, m_encodeQuality, m_sceneSensitivity }) {
        w->installEventFilter(guard);
        w->setFocusPolicy(Qt::StrongFocus);
    }
    for (auto* c : { m_mode, m_resolution, m_format, m_audio, m_encoder, m_encodeSpeed }) {
        c->setMinimumContentsLength(8);
        c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        connect(c, &QComboBox::currentIndexChanged, this, &MainWindow::settingsEdited);
    }
    connect(m_fps, &QComboBox::currentTextChanged, this, &MainWindow::settingsEdited);
    connect(m_fps->lineEdit(), &QLineEdit::editingFinished, this, [this] { m_fps->setCurrentText(QString::number(av_q2d(outputFps()), 'g', 5)); });
    connect(m_speed, &QSlider::valueChanged, this, [this](int v) { speedChosen(speedFromSlider(v)); });
    for (auto* s : { m_artifacts, m_encodeQuality, m_sceneSensitivity }) connect(s, &QSlider::valueChanged, this, &MainWindow::settingsEdited);
    for (auto* c : { m_scene, m_gpuDecode, m_gpuFlow }) connect(c, &QCheckBox::toggled, this, &MainWindow::settingsEdited);
    connect(m_quality, &QButtonGroup::idClicked, this, &MainWindow::settingsEdited);
    connect(m_control, &QButtonGroup::idClicked, this, &MainWindow::settingsEdited);
    connect(m_presets, &QButtonGroup::idClicked, this, [this](int i) {
        m_timeline->endEdit();      // each click is an undo step of its own
        speedChosen(kPresets[i]);
        m_timeline->endEdit();
    });
    connect(m_speed, &QSlider::sliderPressed, m_timeline, &Timeline::endEdit);
    connect(m_reset, &QPushButton::clicked, this, &MainWindow::resetSettings);
    connect(m_speedMode, &QButtonGroup::idClicked, this, &MainWindow::settingsEdited);
    connect(m_shape, &QButtonGroup::idClicked, this, [this](int i) {
        if (const auto part = m_timeline->activePart()) {
            const auto [in, out] = shapeRamps(kShapes[i], m_timeline->curve().length(*part));
            m_timeline->applyShape(in, out, kDefaultSpeed);
            updateSpeedControls();
        }
    });
    connect(m_graph, &PartGraph::speedDragged, m_timeline, &Timeline::setSpeed);
    connect(m_graph, &PartGraph::rampsDragged, m_timeline, &Timeline::setRamps);
    connect(m_graph, &PartGraph::released, m_timeline, &Timeline::endEdit);
    connect(m_keyframe, &QToolButton::clicked, this, &MainWindow::toggleKeyframe);
    connect(m_addSlow, &QPushButton::clicked, this, &MainWindow::addSlowPart);


    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(page);
    return scroll;
}

QWidget* MainWindow::buildExportBar() {
    auto* bar = new QWidget;
    bar->setObjectName("exportBar");
    bar->setAttribute(Qt::WA_StyledBackground);
    auto* v = new QVBoxLayout(bar);
    v->setContentsMargins(16, 12, 16, 14);
    v->setSpacing(8);
    auto* folderRow = new QHBoxLayout;
    m_folder = new QLineEdit;
    m_folder->setPlaceholderText(tr("Save next to the source"));
    m_folder->setAccessibleName(tr("Output folder"));
    m_folder->setClearButtonEnabled(true);
    auto* browse = iconButton(theme::Folder, tr("Choose the output folder"));
    folderRow->addWidget(m_folder, 1);
    folderRow->addWidget(browse);
    v->addLayout(folderRow);
    auto* buttons = new QHBoxLayout;
    m_addToQueue = new QPushButton(tr("Add to queue"));
    m_addToQueue->setToolTip(tr("Queue this video and keep editing"));
    m_export = new QPushButton(tr("Export"));
    m_export->setObjectName("primary");
    m_export->setToolTip(tr("Render this video (Ctrl+E)"));
    buttons->addWidget(m_addToQueue, 1);
    buttons->addWidget(m_export, 1);
    v->addLayout(buttons);
    connect(browse, &QToolButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, tr("Output folder"), m_folder->text());
        if (!d.isEmpty()) { m_folder->setText(QDir::toNativeSeparators(d)); saveSettings(); }
    });
    connect(m_folder, &QLineEdit::editingFinished, this, &MainWindow::saveSettings);
    connect(m_export, &QPushButton::clicked, this, [this] { enqueueCurrent(true); });
    connect(m_addToQueue, &QPushButton::clicked, this, [this] { enqueueCurrent(false); });
    return bar;
}

QWidget* MainWindow::buildSidebar() {
    auto* side = new QWidget;
    side->setObjectName("sidebar");
    side->setAttribute(Qt::WA_StyledBackground);
    side->setFixedWidth(316);
    auto* v = new QVBoxLayout(side);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    m_tabs = new QButtonGroup(this);
    auto* tabs = segments(m_tabs, { tr("Settings"), tr("Queue") }, 0);
    tabs->layout()->setContentsMargins(16, 14, 16, 2);
    m_queueTab = qobject_cast<QPushButton*>(m_tabs->button(1));
    v->addWidget(tabs);
    m_pages = new QStackedWidget;
    m_pages->addWidget(buildSettingsPage());
    m_pages->addWidget(new QueueView(m_queue));
    v->addWidget(m_pages, 1);
    v->addWidget(buildExportBar());
    connect(m_tabs, &QButtonGroup::idClicked, m_pages, &QStackedWidget::setCurrentIndex);
    return side;
}

void MainWindow::buildShortcuts() {
    const auto add = [this](const QKeySequence& key, auto action) { connect(new QShortcut(key, this), &QShortcut::activated, this, action); };
    add(QKeySequence::Open, [this] {
        const QString f = QFileDialog::getOpenFileName(this, tr("Open video"), QFileInfo(m_info.path).path(), tr(kVideoFilter));
        if (!f.isEmpty()) openFile(f);
    });
    add(Qt::CTRL | Qt::Key_E, [this] { if (m_export->isEnabled()) enqueueCurrent(true); });
    add(Qt::Key_Space, [this] { togglePlay(); });
    add(Qt::Key_Left, [this] { stepFrames(-1); });
    add(Qt::Key_Right, [this] { stepFrames(1); });
    add(Qt::SHIFT | Qt::Key_Left, [this] { seekTo(m_position - 1); });
    add(Qt::SHIFT | Qt::Key_Right, [this] { seekTo(m_position + 1); });
    add(Qt::Key_Home, [this] { seekTo(m_in); });
    add(Qt::Key_End, [this] { seekTo(m_out); });
    add(Qt::Key_I, [this] { setTrimPoint(true); });
    add(Qt::Key_O, [this] { setTrimPoint(false); });
    add(Qt::Key_M, [this] { m_muteButton->toggle(); });
    add(Qt::Key_Delete, [this] { m_timeline->removeActive(); });
    add(Qt::Key_K, [this] { toggleKeyframe(); });
    add(Qt::SHIFT | Qt::Key_K, [this] { m_timeline->stepKeyframe(-1); });
    add(Qt::CTRL | Qt::Key_K, [this] { m_timeline->stepKeyframe(1); });
    add(Qt::Key_S, [this] { addSlowPart(); });
    add(QKeySequence::Undo, [this] { m_timeline->undo(); });
    add(Qt::CTRL | Qt::Key_Y, [this] { m_timeline->redo(); });
    add(Qt::CTRL | Qt::SHIFT | Qt::Key_Z, [this] { m_timeline->redo(); });
}

// ---------------------------------------------------------------- opening files

void MainWindow::openFiles(const QStringList& paths) {
    if (paths.size() == 1) openFile(paths.front());
    else if (!paths.isEmpty()) queueBatch(paths);
}

void MainWindow::openFile(const QString& path) {
    m_fileLabel->setText(tr("Opening %1").arg(QFileInfo(path).fileName()));
    const int generation = ++m_openGeneration;
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, path, generation] {
        MediaInfo info;
        QString error;
        try { info = probeMedia(path); }
        catch (const std::exception& e) { error = QString::fromUtf8(e.what()); }
        QMetaObject::invokeMethod(qApp, [self, info, error, path, generation] {
            if (!self || generation != self->m_openGeneration) return;
            if (error.isEmpty()) return self->loaded(info);
            self->updateSummary();
            self->showError(tr("Could not open %1").arg(QFileInfo(path).fileName()), error);
        });
    });
}

void MainWindow::loaded(const MediaInfo& info) {
    m_engine->setSource(info);
    m_info = info;
    m_in = m_position = 0;
    m_out = info.duration;
    m_view->clear();
    m_view->setMessage({}, {});
    m_timeline->setSource(info);
    m_transport->setEnabled(true);
    m_speedMode->button(0)->setChecked(true);
    updateResolutions();
    settingsEdited();
}

void MainWindow::queueBatch(const QStringList& paths) {
    QPointer<MainWindow> self(this);
    m_tabs->button(1)->click();
    QThreadPool::globalInstance()->start([self, paths] {
        std::vector<MediaInfo> infos;
        QStringList failed;
        for (const auto& path : paths) {
            try { infos.push_back(probeMedia(path)); }
            catch (const std::exception& e) { failed << QFileInfo(path).fileName() + ": " + QString::fromUtf8(e.what()); }
        }
        QMetaObject::invokeMethod(qApp, [self, infos, failed] {
            if (!self) return;
            for (const auto& info : infos) {
                self->m_queue->add(self->makeJob(info, self->mapFor(info, true)));
            }
            if (!failed.isEmpty()) self->showError(tr("Some files were skipped"), failed.join('\n'));
        });
    });
}

void MainWindow::showError(const QString& title, const QString& text) {
    QMessageBox box(QMessageBox::Warning, "FluidMotion", title, QMessageBox::Ok, this);
    box.setInformativeText(text);
    box.exec();
}

void MainWindow::dragEnterEvent(QDragEnterEvent* e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* e) {
    QStringList paths;
    for (const QUrl& url : e->mimeData()->urls())
        if (url.isLocalFile() && QFileInfo(url.toLocalFile()).isFile()) paths << url.toLocalFile();
    openFiles(paths);
}

// ---------------------------------------------------------------- settings

bool MainWindow::curved() const { return m_speedMode->checkedId() == 1; }
bool MainWindow::jumps() const { return curved() && !m_timeline->curve().marks().empty(); }

/// The slider and the speed buttons act on the whole video, or on the part with the playhead.
void MainWindow::speedChosen(double value) {
    if (curved()) return m_timeline->setSpeed(value);
    m_constantSpeed = value;
    settingsEdited();
}

void MainWindow::toggleKeyframe() {
    if (m_info.path.isEmpty()) return;
    const bool enter = !curved();       // the first keyframe opens the mode it belongs to
    if (enter) {
        m_speedMode->button(1)->setChecked(true);
        settingsEdited();
        if (m_timeline->keyframeAtPlayhead()) return;
    }
    m_timeline->toggleKeyframe();
}

void MainWindow::addSlowPart() {
    if (m_info.path.isEmpty()) return;
    if (!curved()) {
        m_speedMode->button(1)->setChecked(true);
        settingsEdited();
    }
    if (!m_timeline->addSlowPart(kDefaultSpeed))
        QToolTip::showText(m_addSlow->mapToGlobal(QPoint(0, m_addSlow->height())), tr("There is no room left at normal speed."), m_addSlow);
}

void MainWindow::updateSpeedControls() {
    const bool curve = curved();
    const auto part = curve ? m_timeline->activePart() : std::nullopt;
    const SpeedCurve& speeds = m_timeline->curve();
    const bool usable = !curve || part;
    const double value = !curve ? m_constantSpeed : part ? speeds.parts()[*part].speed : 1.0;
    m_speedLabel->setText(formatSpeed(value));
    {
        const QSignalBlocker block(m_speed);
        m_speed->setValue(sliderFromSpeed(value));
    }
    m_presets->setExclusive(false);     // no button is lit for speeds in between
    for (int i = 0; i < int(std::size(kPresets)); ++i) {
        m_presets->button(i)->setChecked(usable && std::abs(value - kPresets[i]) < 0.001);
        m_presets->button(i)->setEnabled(usable);
    }
    m_presets->setExclusive(true);
    m_speed->setEnabled(usable);

    // The arrows go from keyframe to keyframe once there are any.
    if (m_backButton->property("jumps") != QVariant(jumps())) {
        const auto set = [this](QToolButton* b, const QIcon& icon, const QString& tip) {
            b->setProperty("jumps", jumps());
            b->setIcon(icon);
            b->setToolTip(tip);
            b->setAccessibleName(tip);
        };
        set(m_backButton, jumps() ? jumpIcon(false) : theme::icon(theme::StepBack), jumps() ? tr("Previous keyframe (Shift+K)") : tr("Previous frame (Left)"));
        set(m_forwardButton, jumps() ? jumpIcon(true) : theme::icon(theme::StepForward), jumps() ? tr("Next keyframe (Ctrl+K)") : tr("Next frame (Right)"));
    }

    const bool here = curve && m_timeline->keyframeAtPlayhead();
    if (m_keyframe->property("here") != QVariant(here)) {
        m_keyframe->setProperty("here", here);
        m_keyframe->setIcon(keyframeIcon(!here));
        m_keyframe->setToolTip(here ? tr("Remove this keyframe (K)") : tr("Add a keyframe at the playhead (K)"));
    }
    if (!curve) return;
    if (part) m_graph->showPart(speeds, *part);
    else if (speeds.marks().empty()) m_graph->showText(tr("Press \u25C6+ where slow motion should start, and again where it should end.\n\nThen choose its speed."));
    else if (speeds.marks().size() == 1) m_graph->showText(tr("Now go to where slow motion should end and press \u25C6+ again."));
    else m_graph->showText(tr("Normal speed outside of the keyframes.\n\nClick a part between two keyframes to change it."));
    const bool ramps = part && (m_graph->hasHandle(false) || m_graph->hasHandle(true));
    m_shapeRow->setEnabled(ramps || (part && value == 1));
    m_shape->setExclusive(false);
    for (int i = 0; i < int(std::size(kShapes)); ++i) {
        bool same = ramps;
        if (ramps) {
            const auto [in, out] = speeds.ramps(*part);
            const auto wanted = shapeRamps(kShapes[i], speeds.length(*part));
            same = (!m_graph->hasHandle(false) || std::abs(in - wanted.first) < 0.002) && (!m_graph->hasHandle(true) || std::abs(out - wanted.second) < 0.002);
        }
        m_shape->button(i)->setChecked(same);
    }
    m_shape->setExclusive(true);
}

AVRational MainWindow::outputFps() const {
    const QString text = m_fps->currentText().trimmed().replace(',', '.');
    const double v = text.toDouble();
    if (v <= 0) return { 60, 1 };
    for (const int base : { 24, 30, 48, 60, 120, 240 })
        if (std::abs(v - base * 1000.0 / 1001) < 0.006) return { base * 1000, 1001 };
    return av_d2q(std::clamp(v, 1.0, 480.0), 1000);
}

InterpolationSettings MainWindow::interpolation() const {
    InterpolationSettings s;
    s.mode = InterpolationMode(m_mode->currentIndex());
    s.quality = Quality(m_quality->checkedId());
    s.artifactReduction = m_artifacts->value();
    s.sceneDetection = m_scene->isChecked();
    s.sceneSensitivity = m_sceneSensitivity->value();
    s.gpuFlow = m_gpuFlow->isEnabled() && m_gpuFlow->isChecked();
    return s;
}

TimeMap MainWindow::mapFor(const MediaInfo& info, bool wholeFile) const {
    const double in = wholeFile ? 0 : m_in, out = wholeFile ? info.duration : m_out;
    if (!curved()) return TimeMap::constant(in, out, m_constantSpeed);
    return TimeMap::curve(in, out, (wholeFile ? m_timeline->curve().scaled(info.duration) : m_timeline->curve()).keys());   // batch: stretched to each clip
}

TimeMap MainWindow::currentMap() const { return mapFor(m_info, false); }

bool MainWindow::automatic() const { return m_control->checkedId() == 0; }

void MainWindow::resetSettings() {
    m_restoring = true;     // one update at the end instead of one per control
    m_control->button(0)->setChecked(true);
    m_constantSpeed = kDefaultSpeed;
    m_speedMode->button(0)->setChecked(true);
    m_mode->setCurrentIndex(0);
    m_quality->button(1)->setChecked(true);
    m_artifacts->setValue(60);
    m_scene->setChecked(true);
    m_sceneSensitivity->setValue(50);
    m_fps->setCurrentText("60");
    m_resolution->setCurrentIndex(0);
    m_format->setCurrentIndex(0);
    m_encodeQuality->setValue(80);
    m_encoder->setCurrentIndex(0);
    m_encodeSpeed->setCurrentIndex(1);
    m_gpuDecode->setChecked(true);
    m_gpuFlow->setChecked(false);
    m_restoring = false;
    settingsEdited();
}

bool MainWindow::isReset() const {
    return automatic() && m_constantSpeed == kDefaultSpeed && !curved() && m_mode->currentIndex() == 0 &&
           m_quality->checkedId() == 1 && m_artifacts->value() == 60 && m_scene->isChecked() && m_sceneSensitivity->value() == 50 &&
           m_fps->currentText() == "60" && m_resolution->currentIndex() == 0 && m_format->currentIndex() == 0 && m_encodeQuality->value() == 80 &&
           m_encoder->currentIndex() == 0 && m_encodeSpeed->currentIndex() == 1 && m_gpuDecode->isChecked() && !m_gpuFlow->isChecked();
}

void MainWindow::settingsEdited() {
    if (m_restoring) return;
    const bool curve = curved(), haveFile = !m_info.path.isEmpty();
    const auto mode = InterpolationMode(m_mode->currentIndex());
    const bool motion = mode == InterpolationMode::OpticalFlow || mode == InterpolationMode::MotionCompensated;
    m_curvePanel->setVisible(curve);
    m_speedMode->button(1)->setEnabled(haveFile);
    m_custom->setVisible(!automatic());
    m_customAdvanced->setVisible(!automatic());
    m_autoNote->setVisible(automatic());
    m_reset->setEnabled(!isReset());
    m_interpolationOptions->setVisible(motion);
    m_scene->setVisible(mode != InterpolationMode::Repeat);
    m_sceneSensitivity->setEnabled(m_scene->isChecked() && mode != InterpolationMode::Repeat);
    m_artifactsValue->setText(m_artifacts->value() ? QString::number(m_artifacts->value()) : tr("Off"));
    m_qualityValue->setText(QString::number(m_encodeQuality->value()));
    const bool prores = kFormats[std::max(0, m_format->currentIndex())].codec == VideoCodec::ProRes;
    m_encoder->setEnabled(!prores);
    m_encodeSpeed->setEnabled(!prores);
    m_export->setEnabled(haveFile);
    m_addToQueue->setEnabled(haveFile);
    m_timeline->setRampVisible(curve);
    updateSpeedControls();
    if (haveFile) {
        PreviewSettings s;
        const ExportSettings job = settingsFor(m_info, currentMap());
        s.map = job.map;
        s.fps = job.fps;
        s.interpolation = job.interpolation;
        s.audio = job.audio;
        s.hardwareDecoding = job.hardwareDecoding;
        m_engine->pause();
        m_engine->setSettings(s);
        m_refresh->start();
    }
    updateSummary();
    saveSettings();
}

void MainWindow::updateSummary() {
    if (m_info.path.isEmpty()) {
        m_summary->clear();
        m_fewFrames->hide();
        m_autoNote->setText(tr("The best settings are chosen for each video."));
        m_timeLabel->clear();
        m_fileLabel->clear();
        return;
    }
    const TimeMap map = currentMap();
    const ExportSettings job = settingsFor(m_info, map);
    const double real = sourceFramesPerSecond(m_info, map);
    m_fewFrames->setVisible(real < kFewSourceFrames);
    if (real < kFewSourceFrames) {
        const double better = std::min(1.0, std::ceil(3 / m_info.frameRate * 20) / 20);
        m_fewFrames->setText((curved() ? tr("Only %1 real frames per second in the slowest part, so fast motion can look wrong. %2 or faster is safer.")
                                      : tr("Only %1 real frames per second at this speed, so fast motion can look wrong. %2 or faster is safer.")).arg(QString::number(real, 'f', 1), formatSpeed(better)));
    }
    m_autoNote->setText(tr("%1, %2 fps, %3").arg(job.interpolation.quality == Quality::High ? tr("Optical flow, high") : tr("Optical flow, balanced"),
                                                 QString::number(av_q2d(job.fps), 'g', 5), job.encoder.codec == VideoCodec::Hevc ? tr("HEVC 10-bit") : tr("H.264")));
    m_summary->setText(tr("%1 becomes %2, %3 frames").arg(formatTime(m_out - m_in), formatTime(map.duration()), locale().toString(qlonglong(RenderPipeline::frameCount(map, job.fps)))));
    if (curved()) updateSpeedControls();     // follows the playhead
    m_timeLabel->setText(tr("%1 / %2").arg(formatTime(map.outputAt(m_position)), formatTime(map.duration())));
    const QString text = QString("%1   %2×%3, %4 fps, %5").arg(QFileInfo(m_info.path).fileName()).arg(m_info.width).arg(m_info.height)
        .arg(QString::number(m_info.frameRate, 'g', 5), m_info.videoCodec.toUpper());
    m_fileLabel->setText(m_info.interlaced ? text + tr(", interlaced") : text);
    m_fileLabel->setToolTip(QDir::toNativeSeparators(m_info.path));
}

void MainWindow::updateResolutions() {
    const QSignalBlocker block(m_resolution);
    const int previous = m_resolution->currentData().toInt();
    m_resolution->clear();
    m_resolution->addItem(m_info.width ? tr("Source (%1×%2)").arg(m_info.width).arg(m_info.height) : tr("Same as source"), 0);
    const int shortSide = std::min(m_info.width, m_info.height);
    for (const int size : { 2160, 1440, 1080, 720, 480 })
        if (!shortSide || size < shortSide) m_resolution->addItem(size == 2160 ? "2160p (4K)" : QString("%1p").arg(size), size);
    m_resolution->setCurrentIndex(std::max(0, m_resolution->findData(previous)));
}

ExportSettings MainWindow::settingsFor(const MediaInfo& info, const TimeMap& map) const {
    ExportSettings job;
    job.input = info.path;
    job.map = map;
    job.audio = AudioMode(m_audio->currentIndex());
    if (automatic()) {
        applyAutoSettings(info, job);
        return job;
    }
    const auto& format = kFormats[std::max(0, m_format->currentIndex())];
    job.fps = outputFps();
    const int size = m_resolution->currentData().toInt(), shortSide = std::min(info.width, info.height);
    if (size > 0 && size < shortSide) {
        job.width = int(std::lround(double(info.width) * size / shortSide / 2)) * 2;
        job.height = int(std::lround(double(info.height) * size / shortSide / 2)) * 2;
    }
    job.interpolation = interpolation();
    job.encoder.codec = format.codec;
    job.encoder.choice = EncoderChoice(m_encoder->currentIndex());
    job.encoder.speed = EncodeSpeed(m_encodeSpeed->currentIndex());
    job.encoder.quality = m_encodeQuality->value();
    job.hardwareDecoding = m_gpuDecode->isChecked();
    return job;
}

ExportSettings MainWindow::makeJob(const MediaInfo& info, const TimeMap& map) const {
    ExportSettings job = settingsFor(info, map);
    job.output = uniqueOutput(job);
    return job;
}

QString MainWindow::uniqueOutput(const ExportSettings& job) const {
    const QFileInfo source(job.input);
    const QString folder = m_folder->text().trimmed().isEmpty() ? source.absolutePath() : QDir::fromNativeSeparators(m_folder->text().trimmed());
    const QString speedText = curved() ? QString("keyframes") : QString::number(job.map.speedAt(job.map.inPoint()), 'f', 2) + "x";
    const QString base = QString("%1_%2_%3fps").arg(source.completeBaseName(), speedText, QString::number(av_q2d(job.fps), 'g', 5));
    const QString extension = automatic() ? "mp4" : kFormats[std::max(0, m_format->currentIndex())].extension;
    QString path = QDir(folder).filePath(base + "." + extension);
    for (int n = 2; QFileInfo::exists(path) || m_queue->usesOutput(path); ++n)
        path = QDir(folder).filePath(QString("%1 (%2).%3").arg(base).arg(n).arg(extension));
    return path;
}

void MainWindow::enqueueCurrent(bool showQueue) {
    if (m_info.path.isEmpty()) return;
    const ExportSettings job = makeJob(m_info, currentMap());
    m_engine->pause();   // leave the cores to the export
    m_queue->add(job);
    if (showQueue) m_tabs->button(1)->click();
}

// ---------------------------------------------------------------- playback and trimming

void MainWindow::seekTo(double seconds) {
    if (m_info.path.isEmpty()) return;
    m_engine->pause();
    m_position = std::clamp(seconds, 0.0, m_info.duration);
    m_timeline->setPosition(m_position);
    m_engine->showFrame(m_position);
    updateSummary();
}

void MainWindow::stepFrames(int count) {
    if (m_info.path.isEmpty()) return;
    const TimeMap map = currentMap();
    const double step = 1 / av_q2d(settingsFor(m_info, map).fps);
    // Snap to the output frame grid, so what is shown is exactly what will be exported.
    const double t = (std::round(map.outputAt(m_position) / step) + count) * step;
    seekTo(map.sourceAt(std::clamp(t, 0.0, map.duration())));
}

void MainWindow::togglePlay() {
    if (m_info.path.isEmpty()) return;
    if (m_engine->isPlaying()) m_engine->pause();
    else m_engine->play(m_position);
}

void MainWindow::setTrimPoint(bool in) {
    if (m_info.path.isEmpty()) return;
    const double gap = std::min(m_info.duration, 0.05);
    if (in) m_in = std::min(m_position, m_out - gap);
    else m_out = std::max(m_position, m_in + gap);
    m_timeline->setTrim(m_in, m_out);
    settingsEdited();
}

// ---------------------------------------------------------------- window

void MainWindow::updateQueueTab() {
    int open = 0;
    for (const auto& j : m_queue->jobs()) open += j.state == Job::Running || j.state == Job::Waiting;
    m_queueTab->setText(open ? tr("Queue (%1)").arg(open) : tr("Queue"));
}

void MainWindow::probeHardware() {
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self] {
        QStringList names;
        for (const auto codec : { VideoCodec::H264, VideoCodec::Hevc })
            if (const auto& found = hardwareEncoders(codec); !found.empty()) names << QString::fromStdString(found.front());
        const QString device = QString::fromStdString(openClDeviceName()).trimmed();
        QMetaObject::invokeMethod(qApp, [self, names, device] {
            if (!self) return;
            self->m_gpuFlow->setEnabled(!device.isEmpty());
            self->m_encoderNote->setText(tr("GPU encoders: %1\nOpenCL: %2").arg(names.isEmpty() ? tr("none") : names.join(", "), device.isEmpty() ? tr("none") : device));
            if (names.isEmpty()) self->m_encoder->removeItem(2);
        });
    });
}

void MainWindow::saveSettings() const {
    if (m_restoring) return;
    QSettings s;
    s.setValue("auto", automatic());
    s.setValue("speed", m_constantSpeed);
    s.setValue("mode", m_mode->currentIndex());
    s.setValue("quality", m_quality->checkedId());
    s.setValue("artifacts", m_artifacts->value());
    s.setValue("sceneDetection", m_scene->isChecked());
    s.setValue("sceneSensitivity", m_sceneSensitivity->value());
    s.setValue("fps", m_fps->currentText());
    s.setValue("format", m_format->currentIndex());
    s.setValue("audio", m_audio->currentIndex());
    s.setValue("encodeQuality", m_encodeQuality->value());
    s.setValue("encoder", m_encoder->currentIndex());
    s.setValue("encodeSpeed", m_encodeSpeed->currentIndex());
    s.setValue("gpuDecode", m_gpuDecode->isChecked());
    s.setValue("gpuFlow", m_gpuFlow->isChecked());
    s.setValue("folder", m_folder->text());
}

void MainWindow::restoreSettings() {
    m_restoring = true;
    QSettings s;
    // Version 1.1 changed what gives the smoothest result, so older picture settings start over once.
    if (s.value("defaults", 1).toInt() < 2) {
        for (const char* key : { "speed", "mode", "quality", "artifacts", "sceneDetection", "sceneSensitivity", "smoothRamp", "fps", "encodeQuality", "gpuFlow" }) s.remove(key);
        s.setValue("defaults", 2);
    }
    const auto combo = [&](QComboBox* c, const char* key) {
        const int i = s.value(key, c->currentIndex()).toInt();
        if (i >= 0 && i < c->count()) c->setCurrentIndex(i);
    };
    m_control->button(s.value("auto", true).toBool() ? 0 : 1)->setChecked(true);
    m_constantSpeed = std::clamp(s.value("speed", kDefaultSpeed).toDouble(), TimeMap::kMinSpeed, TimeMap::kMaxSpeed);
    combo(m_mode, "mode");
    if (auto* b = m_quality->button(s.value("quality", 1).toInt())) b->setChecked(true);
    m_artifacts->setValue(s.value("artifacts", 60).toInt());
    m_scene->setChecked(s.value("sceneDetection", true).toBool());
    m_sceneSensitivity->setValue(s.value("sceneSensitivity", 50).toInt());
    m_fps->setCurrentText(s.value("fps", "60").toString());
    combo(m_format, "format");
    combo(m_audio, "audio");
    m_encodeQuality->setValue(s.value("encodeQuality", 80).toInt());
    combo(m_encoder, "encoder");
    combo(m_encodeSpeed, "encodeSpeed");
    m_gpuDecode->setChecked(s.value("gpuDecode", true).toBool());
    m_gpuFlow->setChecked(s.value("gpuFlow", false).toBool());
    m_folder->setText(s.value("folder").toString());
    restoreGeometry(s.value("geometry").toByteArray());
    m_restoring = false;
}

void MainWindow::showEvent(QShowEvent* e) {
    QMainWindow::showEvent(e);
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(HWND(winId()), 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
}

void MainWindow::closeEvent(QCloseEvent* e) {
    if (m_queue->isBusy()) {
        QMessageBox box(QMessageBox::Question, "FluidMotion", tr("Stop exporting and quit?"), QMessageBox::NoButton, this);
        box.setInformativeText(tr("Unfinished files are deleted. Finished exports are kept."));
        auto* quit = box.addButton(tr("Stop and quit"), QMessageBox::DestructiveRole);
        box.setDefaultButton(box.addButton(tr("Keep exporting"), QMessageBox::RejectRole));
        box.exec();
        if (box.clickedButton() != quit) { e->ignore(); return; }
    }
    QSettings().setValue("geometry", saveGeometry());
    m_engine->pause();
    e->accept();
}
