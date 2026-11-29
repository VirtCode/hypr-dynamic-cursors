#pragma once

#include <hyprutils/math/Vector2D.hpp>
#include <string>
#include <vector>

using Hyprutils::Math::Vector2D;

struct SMorphOutline {
    std::vector<Vector2D> points; // closed outline, normalized to 0..1 of the viewBox
    Vector2D              hotspot{0.5, 0.5};
    bool                  valid = false;

    void clear() {
        points.clear();
        hotspot = {0.5, 0.5};
        valid   = false;
    }
};

namespace SvgOutline {
    /*
        Extracts the main silhouette of an SVG cursor as a normalized, closed
        polyline with exactly `samples` points, ordered consistently so that
        two outlines can be interpolated point-by-point.
    */
    SMorphOutline extract(const std::string& svg, int samples);

    /* Linear interpolation between two normalized outlines. */
    SMorphOutline interpolate(const SMorphOutline& from, const SMorphOutline& to, double t);

    /* Same, but writes into `out`, reusing its storage (no allocation per frame). */
    void interpolateInto(const SMorphOutline& from, const SMorphOutline& to, double t, SMorphOutline& out);

    /* Cyclically shifts `moving` so its vertices pair up with those of `ref`
       with the least total displacement. Call before morphing ref -> moving. */
    void align(const SMorphOutline& ref, SMorphOutline& moving);
}
