#pragma once
// Paths and names. The desktop app uses Qt strings, the Android app has no Qt.
#include <string>

#ifdef FLUIDMOTION_NO_QT
namespace fm {
using Text = std::string;                                           ///< always UTF-8
inline const std::string& utf8(const Text& text) { return text; }
}
#else
#include <QString>
namespace fm {
using Text = QString;
inline std::string utf8(const Text& text) { return text.toStdString(); }
}
#endif
