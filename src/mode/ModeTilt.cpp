#include "ModeTilt.hpp"
#include "utils.hpp"
#include "../config/ConfigManager.hpp"
#include "../compat.hpp"

#include <hyprland/src/Compositor.hpp>
#if DC_HYPRLAND_NEW_API
#include <hyprland/src/state/MonitorState.hpp>
#else
#include <hyprland/src/render/Renderer.hpp>
#endif
#include <numbers>

EModeUpdate CModeTilt::strategy() {
    return TICK;
}

SModeResult CModeTilt::update(Vector2D pos) {
    auto function  = CONFIG(tiltFunction);
    auto limit     = CONFIG(tiltLimit);
    auto window    = CONFIG(tiltWindow);
    auto full_tilt = CONFIG(tiltFull);

    // create samples array
    int max = std::max(1, (int)(DC_MOST_HZ_MONITOR->m_refreshRate / 1000 * window)); // [window]ms worth of history, avoiding divide by 0
    samples.resize(max, pos);
    samples_index = std::min(samples_index, max - 1);

    // capture current sample
    samples[samples_index] = pos;
    int current            = samples_index;
    samples_index          = (samples_index + 1) % max; // increase for next sample
    int first              = samples_index;

    // calculate speed and tilt
    double speed = (samples[current].x - samples[first].x) / window * 1000;

    auto result     = SModeResult();
    result.rotation = activation(function, limit, speed) * (std::numbers::pi / (180.0 / full_tilt));
    return result;
}

void CModeTilt::warp(Vector2D old, Vector2D pos) {
    auto delta = pos - old;

    for (auto& sample : samples)
        sample += delta;
}

void CModeTilt::reset() {
    samples.clear();
    samples_index = 0;
}
