#pragma once

#include <hyprutils/math/Vector2D.hpp>

using namespace Hyprutils::Math;

/* specifies when a mode wants to be updated */
enum EModeUpdate {
    MOVE, // on mouse move
    TICK  // on tick (i.e. every frame)
};

/* result determined by the mode  */
struct SModeResult {
    // rotation of the shape around hotspot
    double rotation = 0;

    // uniform scaling of the shape around hotspot
    double scale = 1;

    // stretch along axis with angle, going through hotspot
    struct {
        double   angle     = 0;
        Vector2D magnitude = Vector2D{1, 1};
    } stretch;

    // perspective pitch around the hotspot while the pointer is held down
    struct {
        double angle    = 0;   // radians, 0 = flat
        double distance = 4.0; // virtual camera distance in cursor heights
    } press;

    void clamp(double angle, double scale, double stretch, double press);
    bool hasDifference(SModeResult* other, double angle, double scale, double stretch, double press);
};

double activation(int function, double max, double value);
