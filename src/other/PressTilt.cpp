#include "PressTilt.hpp"
#include "../config/ConfigManager.hpp"

#include <algorithm>
#include <cmath>

void CPressTilt::press() {
    pressed = true;
}

void CPressTilt::release() {
    pressed = false;
}

void CPressTilt::update() {
    using namespace std::chrono;

    const auto now = steady_clock::now();
    double     dt  = lastUpdate.time_since_epoch().count() ? duration<double>(now - lastUpdate).count() : 1.0 / 60.0;
    lastUpdate = now;
    dt         = std::clamp(dt, 0.0, 0.05); // don't explode after a suspend

    const double duration = std::clamp((int)CONFIG(pressDuration), 50, 5000) / 1000.0;
    const double zeta     = std::clamp((float)CONFIG(pressDamping), 0.1f, 1.0f);
    const double omega    = 8.0 / duration; // same envelope as the morph spring
    const double target   = pressed ? 1.0 : 0.0;

    velocity += ((target - value_) * omega * omega - velocity * 2.0 * zeta * omega) * dt;
    value_ += velocity * dt;

    if (!pressed && value_ <= 0.0001 && std::abs(velocity) <= 0.0001) {
        value_   = 0.0;
        velocity = 0.0;
    }
}

double CPressTilt::value() const {
    return std::clamp(value_, 0.0, 1.0);
}
