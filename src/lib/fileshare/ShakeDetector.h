/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <cmath>
#include <cstdint>
#include <deque>

namespace deskflow::fileshare {

//! Recognizes the pointer moved quickly in circles ("where is my cursor?").
//! Pure logic: positions in logical pixels, times in milliseconds.
class ShakeDetector
{
public:
  //! Adds a position; true when it completes a shake.
  bool add(int64_t ms, double x, double y)
  {
    if (!m_points.empty() && m_points.back().x == x && m_points.back().y == y) {
      m_still = ms - m_points.back().ms > kWindowMs;
      if (m_still)
        m_points.clear();
      return false;
    }
    m_points.push_back({ms, x, y});
    while (!m_points.empty() && ms - m_points.front().ms > kWindowMs)
      m_points.pop_front();
    if (ms - m_lastShake < kCooldownMs || m_points.size() < 6)
      return false;

    // how far it went and how much its direction turned, over the last moment
    double path = 0;
    double turned = 0;
    double lastAngle = 0;
    bool haveAngle = false;
    for (size_t i = 1; i < m_points.size(); ++i) {
      const double dx = m_points[i].x - m_points[i - 1].x;
      const double dy = m_points[i].y - m_points[i - 1].y;
      const double step = std::hypot(dx, dy);
      if (step < kMinStep)
        continue;
      path += step;
      const double angle = std::atan2(dy, dx);
      if (haveAngle) {
        double delta = angle - lastAngle;
        while (delta > kPi)
          delta -= 2 * kPi;
        while (delta < -kPi)
          delta += 2 * kPi;
        turned += std::fabs(delta);
      }
      lastAngle = angle;
      haveAngle = true;
    }
    if (path < kMinPath || turned < kMinTurns * 2 * kPi)
      return false;
    m_lastShake = ms;
    m_points.clear();
    return true;
  }

private:
  struct Point
  {
    int64_t ms;
    double x;
    double y;
  };

  static constexpr double kPi = 3.14159265358979323846;
  static constexpr int64_t kWindowMs = 700;    //!< the circles are drawn within this time
  static constexpr int64_t kCooldownMs = 2000; //!< no new trail right after one
  static constexpr double kMinStep = 3;        //!< jitter is not movement
  static constexpr double kMinPath = 900;      //!< a quick, wide gesture, not ordinary pointing
  static constexpr double kMinTurns = 1.5;     //!< at least one and a half circles

  std::deque<Point> m_points;
  int64_t m_lastShake = -kCooldownMs;
  bool m_still = false;
};

} // namespace deskflow::fileshare
