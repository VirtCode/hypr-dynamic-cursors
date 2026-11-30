#pragma once

#include <chrono>

/* Spring state for the pointer-down "dip into the page" tilt. */
class CPressTilt {
  public:
    void press();
    void release();

    /* advance the spring, called once per cursor tick */
    void update();

    /* 0 = flat, 1 = fully pitched back */
    double value() const;

  private:
    bool   pressed = false;
    double value_  = 0.0;
    double velocity = 0.0;

    std::chrono::steady_clock::time_point lastUpdate{};
};
