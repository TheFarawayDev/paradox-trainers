// Paradox app: the startup animation (just under 3 s, skippable).
//
// It happens in a small 3D space. The camera flies in low over a grid floor that runs off to the
// horizon, with thin posts standing on it and dust streaking past. The brand mark comes in from
// the distance, turning, and the name's letters stand up one after another. A glass panel that was
// lying on the floor stands up into the middle: on it a value, "Gold", counts up while its trace
// climbs, floating just off the glass, and both stop where a keycap is pressed (9,999, "Frozen":
// the same picture as the website's hero). The press knocks the panel back and sends a ring out over
// the floor. Under it, what startup really did swings in as a short checklist (catalog, store scan,
// games found). The camera keeps swinging slowly round all of it. On the way out the panel and the
// list fly at the viewer and past, the brand travels to its place at the top of the sidebar and the
// backdrop clears to the library already drawn behind it. Any click or key skips it. One easing
// curve (cubic out).
//
// Everything is still laid out flat in window pixels and then moved through one camera, so with
// the camera square on the picture is the flat layout exactly (see the notes in splash.cpp).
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
    static constexpr double kLength = 2.90;   // seconds, fade-out included

    void start(double now);
    // Draws over the whole viewport and swallows input while it shows. 'steps' is the checklist
    // (LibraryWindow::splashSteps). Returns false once it is over.
    bool draw(double now, const std::vector<std::string>& steps);
    // Harness: draw the moment 't' seconds in, without input handling or ending.
    void drawAt(double t, const std::vector<std::string>& steps);
    bool active() const { return start_ >= 0; }
    // True while draw() at this time would still draw the brand (the window leaves its own out).
    bool showsBrand(double now) const;

private:
    void render(double t, double fade, const std::vector<std::string>& steps);

    double start_ = -1;
    double skipAt_ = -1;   // when the user skipped (fade out from there)
};

}  // namespace paradox::app
