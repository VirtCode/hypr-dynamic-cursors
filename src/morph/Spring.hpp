#pragma once

#include <algorithm>
#include <cmath>

namespace MorphSpring {

/*
    Closed-form unit-step response for a damped spring.

    The decay rate is fixed at 8 / duration, preserving the old critically
    damped settle time. Lower damping ratios keep that envelope but introduce
    overshoot and oscillation.
*/
struct SSpring {
    double duration = 0.3;
    double damping  = 0.7;

    double value(double elapsed) const {
        if (elapsed <= 0.0)
            return 0.0;

        const double decay = 8.0 / std::max(0.001, duration);
        const double zeta  = std::clamp(damping, 0.1, 1.0);

        if (zeta >= 0.9999)
            return 1.0 - (1.0 + decay * elapsed) * std::exp(-decay * elapsed);

        const double damped = decay * std::sqrt(1.0 - zeta * zeta) / zeta;
        return 1.0 - std::exp(-decay * elapsed) * (std::cos(damped * elapsed) + (decay / damped) * std::sin(damped * elapsed));
    }
};

} // namespace MorphSpring
