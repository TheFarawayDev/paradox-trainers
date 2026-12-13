// Paradox app: the startup animation (about 2.5 s, skippable).
//
// A grid opens out from the middle of the window under a soft sky-blue light. The brand mark and
// name settle in and a light passes over the name. In a glass panel below, a value trace climbs
// across a small memory map and goes flat where a keycap is pressed ("frozen at 9,999", the same
// picture as the website's hero). Under it, what startup really did appears as a short checklist
// (catalog, store scan, games found) with a thin progress line, and the whole layer fades into the
// library already drawn behind it. Any click or key skips it. One easing curve (cubic out).
//
// Off when the user turned it off in Settings (startup_animation = 0) or Windows animations are off
// (main.cpp checks SPI_GETCLIENTAREAANIMATION). The render harness draws one frozen moment with
// --splash <seconds>.
#pragma once
#include <string>
#include <vector>

namespace paradox::app {

class Splash {
public:
    static constexpr double kLength = 2.55;   // seconds, fade-out included

    void start(double now);
    // Draws over the whole viewport and swallows input while it shows. 'steps' is the checklist
    // (LibraryWindow::splashSteps). Returns false once it is over.
    bool draw(double now, const std::vector<std::string>& steps);
    // Harness: draw the moment 't' seconds in, without input handling or ending.
    void drawAt(double t, const std::vector<std::string>& steps);
    bool active() const { return start_ >= 0; }

private:
    void render(double t, double fade, const std::vector<std::string>& steps);

    double start_ = -1;
    double skipAt_ = -1;   // when the user skipped (fade out from there)
};

}  // namespace paradox::app
