#include "Theme.h"

#include <QDir>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QStandardPaths>
#include <QStyleFactory>

#include <cmath>

namespace theme {

QFont glyphFont(int pixelSize) {
    QFont f(QStringLiteral("Segoe MDL2 Assets"));
    f.setPixelSize(pixelSize);
    f.setStyleStrategy(QFont::PreferAntialias);
    return f;
}

QIcon icon(Glyph glyph, const QColor& color, int size) {
    QIcon result;
    for (const auto& [mode, tint] : { std::pair(QIcon::Normal, color), std::pair(QIcon::Disabled, QColor(0x55, 0x54, 0x60)) }) {
        QPixmap pixmap(size * 3, size * 3);   // sharp up to 300 % scaling
        pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);
        p.setFont(glyphFont(size * 3));
        p.setPen(tint);
        p.drawText(pixmap.rect(), Qt::AlignCenter, QString(QChar(char16_t(glyph))));
        p.end();
        result.addPixmap(pixmap, mode);
    }
    return result;
}

/// Style sheets can only reference image files, so the two small marks are drawn once per run.
static QString markImage(const QString& name, Glyph glyph, const QColor& color) {
    const QDir dir(QStandardPaths::writableLocation(QStandardPaths::TempLocation) + "/FluidMotion");
    dir.mkpath(".");
    const QString path = dir.filePath(name);
    icon(glyph, color, 12).pixmap(QSize(36, 36)).save(path);
    return path;
}

void apply(QApplication& app) {
    app.setStyle(QStyleFactory::create("Fusion"));
    QFont font("Segoe UI");
    font.setPixelSize(13);
    app.setFont(font);

    QPalette p;
    p.setColor(QPalette::Window, kWindow);
    p.setColor(QPalette::WindowText, kText);
    p.setColor(QPalette::Base, kRaised);
    p.setColor(QPalette::AlternateBase, kPanel);
    p.setColor(QPalette::Text, kText);
    p.setColor(QPalette::Button, kRaised);
    p.setColor(QPalette::ButtonText, kText);
    p.setColor(QPalette::Highlight, kAccent);
    p.setColor(QPalette::HighlightedText, QColor(0x14, 0x10, 0x20));
    p.setColor(QPalette::ToolTipBase, kRaised);
    p.setColor(QPalette::ToolTipText, kText);
    p.setColor(QPalette::PlaceholderText, kMuted);
    for (const auto role : { QPalette::WindowText, QPalette::Text, QPalette::ButtonText })
        p.setColor(QPalette::Disabled, role, QColor(0x62, 0x60, 0x6e));
    app.setPalette(p);

    const QString arrow = markImage("arrow.png", ChevronDown, kMuted);
    const QString check = markImage("check.png", Glyph(0xE73E), QColor(0x14, 0x10, 0x20));
    app.setStyleSheet(QStringLiteral(R"(
        QToolTip { background: #24242c; color: #e9e8ef; border: 1px solid #3a3a46; padding: 4px 6px; }
        #sidebar, #transport, #header { background: #19191f; }
        #header { border-bottom: 1px solid #2e2e38; }
        #sidebar { border-left: 1px solid #2e2e38; }
        #sidebar QScrollArea, #sidebar QScrollArea > QWidget > QWidget { background: transparent; border: none; }
        #brand { font-size: 15px; font-weight: 600; }
        #section { font-size: 13px; font-weight: 600; color: #e9e8ef; }
        #muted { color: #9a98a8; }
        #notice { color: #e3b673; }
        #speedValue { font-size: 30px; font-weight: 600; }
        #exportBar { border-top: 1px solid #2e2e38; }
        QPushButton, QToolButton { background: #24242c; border: 1px solid #33333e; border-radius: 6px; padding: 6px 12px; }
        QPushButton:hover, QToolButton:hover { background: #2d2d37; }
        QPushButton:pressed, QToolButton:pressed { background: #1e1e25; }
        QPushButton:focus, QToolButton:focus, QComboBox:focus, QLineEdit:focus { border-color: #9d7bf5; }
        QPushButton:disabled { color: #62606e; }
        QPushButton#primary { background: #9d7bf5; border-color: #9d7bf5; color: #14101f; font-weight: 600; padding: 9px 12px; }
        QPushButton#primary:hover { background: #ad90f8; }
        QPushButton#primary:pressed { background: #8a68e3; }
        QPushButton#primary:disabled { background: #2b2836; border-color: #2b2836; color: #6d6980; }
        QPushButton#primary:focus { border-color: #e9e8ef; }
        QToolButton#flat, QPushButton#flat { background: transparent; border: 1px solid transparent; padding: 5px; }
        QToolButton#flat:hover, QPushButton#flat:hover { background: #2a2a33; }
        QToolButton#flat:focus, QPushButton#flat:focus { border-color: #9d7bf5; }
        QPushButton::menu-indicator { image: url(%1); width: 10px; height: 10px; subcontrol-origin: padding; subcontrol-position: right center; right: 10px; }
        QMenu { background: #24242c; border: 1px solid #3a3a46; padding: 4px; }
        QMenu::item { padding: 6px 18px 6px 10px; border-radius: 4px; }
        QMenu::item:selected { background: #3a3157; }
        QMenu::item:disabled { color: #62606e; }
        QMenu::icon { padding-left: 8px; }
        QPushButton[segment="true"]:disabled { color: #55545f; }
        QPushButton#disclosure { background: transparent; border: none; text-align: left; padding: 4px 0; color: #9a98a8; }
        QPushButton#disclosure:hover, QPushButton#disclosure:focus { color: #e9e8ef; }
        QPushButton[segment="true"] { background: #212128; border: 1px solid #2e2e38; border-radius: 0; padding: 5px 10px; color: #9a98a8; }
        QPushButton[segment="true"]:hover { color: #e9e8ef; }
        QPushButton[segment="true"]:checked { background: #3a3157; color: #f1edff; border-color: #56468a; }
        QPushButton[segment="true"]:focus { border-color: #9d7bf5; }
        QPushButton[first="true"] { border-top-left-radius: 6px; border-bottom-left-radius: 6px; }
        QPushButton[last="true"] { border-top-right-radius: 6px; border-bottom-right-radius: 6px; }
        QComboBox, QLineEdit { background: #212128; border: 1px solid #33333e; border-radius: 6px; padding: 5px 9px; min-height: 18px; selection-background-color: #56468a; selection-color: #f1edff; }
        QComboBox:hover, QLineEdit:hover { border-color: #454553; }
        QComboBox::drop-down { border: none; width: 24px; }
        QComboBox::down-arrow { image: url(%1); width: 10px; height: 10px; }
        QComboBox QLineEdit { border: none; padding: 0; background: transparent; }
        QComboBox QAbstractItemView { background: #24242c; border: 1px solid #3a3a46; outline: none; selection-background-color: #3a3157; selection-color: #f1edff; }
        QCheckBox { spacing: 8px; }
        QCheckBox::indicator { width: 15px; height: 15px; border: 1px solid #4a4a58; border-radius: 4px; background: #212128; }
        QCheckBox::indicator:hover, QCheckBox::indicator:focus { border-color: #9d7bf5; }
        QCheckBox::indicator:checked { background: #9d7bf5; border-color: #9d7bf5; image: url(%2); }
        QSlider::groove:horizontal { height: 4px; background: #33333e; border-radius: 2px; }
        QSlider::sub-page:horizontal { background: #9d7bf5; border-radius: 2px; }
        QSlider::handle:horizontal { width: 14px; height: 14px; margin: -5px 0; border-radius: 7px; background: #e9e8ef; }
        QSlider::handle:horizontal:hover, QSlider::handle:horizontal:focus { background: #cbb8ff; }
        QSlider::sub-page:horizontal:disabled { background: #45424f; }
        QSlider::handle:horizontal:disabled { background: #6d6b78; }
        QProgressBar { background: #2b2b34; border: none; border-radius: 2px; max-height: 4px; min-height: 4px; }
        QProgressBar::chunk { background: #9d7bf5; border-radius: 2px; }
        QScrollBar:vertical { background: transparent; width: 10px; margin: 0; }
        QScrollBar::handle:vertical { background: #3a3a46; border-radius: 4px; min-height: 30px; margin: 1px; }
        QScrollBar::handle:vertical:hover { background: #4c4c5a; }
        QScrollBar::add-line, QScrollBar::sub-line, QScrollBar::add-page, QScrollBar::sub-page { background: none; height: 0; }
        #jobRow { background: #202027; border-radius: 8px; }
        #jobRow QLabel { background: transparent; }
    )").arg(arrow, check));
}

} // namespace theme

QString formatTime(double seconds, bool fractions) {
    seconds = std::max(0.0, seconds);
    const auto total = qint64(fractions ? std::floor(seconds * 100 + 0.5) : std::floor(seconds + 0.5) * 100);
    const qint64 h = total / 360000, m = total / 6000 % 60, s = total / 100 % 60, c = total % 100;
    QString text = h ? QString("%1:%2:%3").arg(h).arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'))
                     : QString("%1:%2").arg(m).arg(s, 2, 10, QChar('0'));
    return fractions ? text + QString(".%1").arg(c, 2, 10, QChar('0')) : text;
}

QString formatSpeed(double speed) { return QString::number(speed, 'f', 2) + QChar(0x00D7); }
