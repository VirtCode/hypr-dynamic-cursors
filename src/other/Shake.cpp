#include "../config/ConfigManager.hpp"
#include "../compat.hpp"
#include "Shake.hpp"

#include <algorithm>
#include <chrono>
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/animation/AnimationManager.hpp>
#include <hyprland/src/ipc/s2/S2.hpp>
#include <hyprutils/animation/AnimationConfig.hpp>
#if DC_HYPRLAND_NEW_API
#include <hyprland/src/state/MonitorState.hpp>
#else
#include <hyprland/src/render/Renderer.hpp>
#endif
#include <hyprland/src/event/EventBus.hpp>

CShake::CShake() {
    // the timing and the bezier are quite crucial, as things will break down if they are just changed slightly
    // this is not ideal and should be fixed some time in the future, then it may be made configurable (if it has a substantial enough effect on behaviour)

    int time = 400;

    // add custom bezier (and read it after config reload)
    static auto bezier = "dynamic-cursors-magnification";
    Animation::mgr()->addBezierWithName(bezier, {0.22, 1.0}, {0.36, 1.0});
    static const auto LISTENER = Event::bus()->m_events.config.reloaded.listen([&]() -> void { Animation::mgr()->addBezierWithName(bezier, {0.22, 1.0}, {0.36, 1.0}); });

    // wtf is this struct, what is pValues?
    static SP<SAnimationPropertyConfig> properties = makeShared<SAnimationPropertyConfig>();
    properties->internalBezier                     = bezier;
    properties->internalSpeed                      = time / 100.f;
    properties->internalEnabled                    = 1;
    properties->pValues                            = properties;

    Animation::mgr()->createAnimation(1.f, zoom, properties, AVARDAMAGE_NONE);
}

double CShake::update(Vector2D pos) {

    const auto MOSTHZMONITOR = DC_MOST_HZ_MONITOR;
    int max = std::max(1, (int)(MOSTHZMONITOR->m_refreshRate)); // 1s worth of history, avoiding divide by 0
    samples.resize(max);
    samples_distance.resize(max);
    samples_index = std::min(samples_index, max - 1);

    int previous                    = samples_index == 0 ? max - 1 : samples_index - 1;
    samples[samples_index]          = Vector2D{pos};
    samples_distance[samples_index] = samples[samples_index].distance(samples[previous]);
    samples_index                   = (samples_index + 1) % max; // increase for next sample

    // The idea for this algorithm was largely inspired by KDE Plasma
    // https://invent.kde.org/plasma/kwin/-/blob/master/src/plugins/shakecursor/shakedetector.cpp

    // calculate total distance travelled
    double trail = 0;
    for (double distance : samples_distance)
        trail += distance;

    // calculate diagonal of bounding box travelled within
    double left = 1e100, right = 0, bottom = 0, top = 1e100;
    for (Vector2D position : samples) {
        left   = std::min(left, position.x);
        right  = std::max(right, position.x);
        top    = std::min(top, position.y);
        bottom = std::max(bottom, position.y);
    }
    double diagonal = Vector2D{left, top}.distance(Vector2D(right, bottom));

    // if diagonal sufficiently large and over threshold
    double amount = (trail / diagonal) - CONFIG(shakeThreshold);
    if (diagonal > 100 && amount > 0) {
        float delta = 1.F / MOSTHZMONITOR->m_refreshRate;

        float next = this->zoom->goal();

        if (!started)
            next = CONFIG(shakeBase);                                                      // start on base zoom
        next += delta * (CONFIG(shakeSpeed) + (amount * amount) * CONFIG(shakeInfluence)); // increase when moving

        float limit = CONFIG(shakeLimit);
        if (limit > 1)
            next = std::min(limit, next); // limit overall zoom

        *this->zoom = next;
        this->end   = steady_clock::now() + milliseconds(CONFIG(shakeTimeout));
        started     = true;
    } else {
        if (started && end < std::chrono::steady_clock::now()) {
            *this->zoom = 1;
            started     = false;
        }
    }

    if (CONFIG(shakeIPC)) {
        if (started || this->zoom->value() > 1) {
            if (!ipc) {
                IPC::Socket2::sock()->postEvent({IPC_SHAKE_START});
                ipc = true;
            }

            IPC::Socket2::sock()->postEvent({IPC_SHAKE_UPDATE, std::format("{},{},{},{},{}", (int)pos.x, (int)pos.y, trail, diagonal, this->zoom->value())});
        } else {
            if (ipc) {
                IPC::Socket2::sock()->postEvent({IPC_SHAKE_END});
                ipc = false;
            }
        }
    }

    return this->zoom->value();
}

void CShake::force(std::optional<int> duration, std::optional<float> size) {
    started     = true;
    *this->zoom = size.value_or(CONFIG(shakeBase));
    this->end   = steady_clock::now() + milliseconds(duration.value_or(CONFIG(shakeTimeout)));
}

void CShake::reset() {
    started = false;
    zoom->setValueAndWarp(1.F);
    samples.clear();
    samples_distance.clear();
    samples_index = 0;

    if (ipc) {
        IPC::Socket2::sock()->postEvent({IPC_SHAKE_END});
        ipc = false;
    }
}

void CShake::warp(Vector2D old, Vector2D pos) {
    auto delta = pos - old;

    for (auto& sample : samples)
        sample += delta;
}
