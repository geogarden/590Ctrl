#pragma once

#include <QColor>
#include <algorithm>

namespace cwPalette {

inline constexpr QRgb ramp[] = {
    0xff020e28, 0xff052458, 0xff00589a, 0xff00afce,
    0xff45f4ed, 0xffc1ffe4, 0xffffed73, 0xfffffcf0
};
inline constexpr QRgb pitch = 0xffffc36b;

inline QRgb color(double level)
{
    const double x = std::clamp(level, 0.0, 1.0) * 7;
    const int n = std::min(int(x), 6);
    const auto mix = [x, n](int a, int b) { return qRound(a + (b - a) * (x - n)); };
    const QRgb a = ramp[n], b = ramp[n + 1];
    return qRgb(mix(qRed(a), qRed(b)), mix(qGreen(a), qGreen(b)), mix(qBlue(a), qBlue(b)));
}

} // namespace cwPalette
