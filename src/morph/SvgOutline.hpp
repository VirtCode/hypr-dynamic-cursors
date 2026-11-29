#pragma once

#include <hyprutils/math/Vector2D.hpp>
#include <string>
#include <vector>

using Hyprutils::Math::Vector2D;

struct SMorphPaint {
    double r = 0, g = 0, b = 0, a = 1;
};

struct SMorphStyle {
    SMorphPaint fill{0, 0, 0, 1};
    SMorphPaint stroke{1, 1, 1, 0};
    double     strokeWidth = 1.0 / 24.0;
    double     opacity     = 1.0;
};

struct SMorphOutline {
    std::vector<Vector2D> points; // closed outline, normalized to 0..1 of the viewBox
    Vector2D              hotspot{0.5, 0.5};
    SMorphStyle           style;
    bool                  valid = false;

    void clear() {
        points.clear();
        hotspot = {0.5, 0.5};
        style   = {};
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

    /* Per-vertex and hotspot easing; style follows `hotspotProgress`. A progress
       vector with the wrong size falls back to uniform interpolation. */
    void interpolateInto(const SMorphOutline& from, const SMorphOutline& to, const std::vector<double>& vertexProgress, double hotspotProgress, SMorphOutline& out);

    /* Shortest perimeter distances from the vertex nearest the target hotspot,
       normalized by half the perimeter. The phases rotate with the vertices. */
    std::vector<double> staggerPhases(const SMorphOutline& target);

    /* Cyclically shifts `moving` so its vertices pair up with those of `ref`
       with the least total displacement. Call before morphing ref -> moving. */
    void align(const SMorphOutline& ref, SMorphOutline& moving);
}
