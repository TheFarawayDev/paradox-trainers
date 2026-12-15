// How large the interface is drawn for the size of the window.
//
// Paradox is designed for a 1280 x 800 window. In a larger window (maximized on a big screen) text,
// controls and spacing grow with it; in a smaller one they shrink a little so the page still fits.
// The answer multiplies the monitor's own scale (DPI), which Windows sets.
#pragma once

#include <algorithm>
#include <cmath>

namespace paradox::app {

inline constexpr int kDesignWidth = 1280;
inline constexpr int kDesignHeight = 800;
inline constexpr float kFitMin = 0.85f;
inline constexpr float kFitMax = 1.5f;

// clientW, clientH: the window's inside in pixels. dpiScale: 1.0 at 96 DPI. Returns kFitMin..kFitMax
// in steps of 0.05, 1.0 for the design size. The interface grows at half the rate of the window, so
// a bigger window shows both more and larger.
inline float fitScale(int clientW, int clientH, float dpiScale)
{
    if (clientW <= 0 || clientH <= 0 || !(dpiScale > 0.0f)) return 1.0f;
    const float fx = static_cast<float>(clientW) / (static_cast<float>(kDesignWidth) * dpiScale);
    const float fy = static_cast<float>(clientH) / (static_cast<float>(kDesignHeight) * dpiScale);
    const float f = std::min(fx, fy);
    const float s = 1.0f + (f - 1.0f) * (f >= 1.0f ? 0.5f : 0.4f);
    return std::round(std::clamp(s, kFitMin, kFitMax) * 20.0f) / 20.0f;
}

}  // namespace paradox::app
