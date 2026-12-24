#pragma once
#include <QApplication>
#include <QColor>
#include <QFont>
#include <QIcon>
#include <QString>

namespace theme {

inline const QColor kWindow{ 0x12, 0x12, 0x16 };
inline const QColor kPanel{ 0x19, 0x19, 0x1f };
inline const QColor kRaised{ 0x24, 0x24, 0x2c };
inline const QColor kLine{ 0x2e, 0x2e, 0x38 };
inline const QColor kText{ 0xe9, 0xe8, 0xef };
inline const QColor kMuted{ 0x9a, 0x98, 0xa8 };
inline const QColor kAccent{ 0x9d, 0x7b, 0xf5 };
inline const QColor kWarning{ 0xe8, 0xb0, 0x5c };
inline const QColor kError{ 0xf0, 0x7a, 0x7a };
inline const QColor kSuccess{ 0x74, 0xc6, 0x9d };

// Glyphs from Segoe MDL2 Assets, present on Windows 10 and 11.
enum Glyph : char16_t {
    Play = 0xE768, Pause = 0xE769, StepBack = 0xE76B, StepForward = 0xE76C, OpenFile = 0xE8E5, Folder = 0xE838,
    Delete = 0xE74D, Cancel = 0xE711, Volume = 0xE767, Muted = 0xE74F, Retry = 0xE72C, Batch = 0xE8FD, ChevronDown = 0xE70D, ChevronRight = 0xE76C
};

void apply(QApplication& app);
QIcon icon(Glyph glyph, const QColor& color = kText, int size = 16);
QFont glyphFont(int pixelSize);

} // namespace theme

QString formatTime(double seconds, bool fractions = true);   ///< 1:02.35 or 1:02
QString formatSpeed(double speed);                           ///< 0.25×
