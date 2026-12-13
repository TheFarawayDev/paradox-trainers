// Paradox app: the startup animation (about 2 s, skippable).
//
// The brand mark and name settle in, a value trace climbs across a faint memory map and goes flat
// where a keycap is pressed ("frozen at 9,999", the same picture as the website's hero), the
// library's status line appears, and the whole layer fades into the library already drawn behind
// it. Any click or key skips it. One easing curve (cubic out) for every movement.
//
// Off when the user turned it off in Settings (startup_animation = 0) or Windows animations are off
// (main.cpp checks SPI_GETCLIENTAREAANIMATION). The render harness draws one frozen moment with
// --splash <seconds>.
#pragma once
#include <string>

namespace paradox::app {

class Splash {
public:
    static constexpr double kLength = 2.2;   // seconds, fade-out included

    void start(double now);
    // Draws over the whole viewport and swallows input while it shows. 'status' is the line under
    // the trace ("Finding your games" until the library is ready). Returns false once it is over.
    bool draw(double now, const std::string& status);
    // Harness: draw the moment 't' seconds in, without input handling or ending.
    void drawAt(double t, const std::string& status);
    bool active() const { return start_ >= 0; }

private:
    void render(double t, double fade, const std::string& status);

    double start_ = -1;
    double skipAt_ = -1;   // when the user skipped (fade out from there)
};

}  // namespace paradox::app
