/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "fileshare/ShakeDetector.h"

#include <QColor>
#include <QElapsedTimer>
#include <QPointF>
#include <QWidget>

#include <deque>

class QTimer;

namespace deskflow::fileshare {

//! Moving the pointer quickly in circles (or shaking it) draws a fading trail
//! behind it for a moment, to find it on large or several screens. Works on
//! whichever computer the pointer is on: the other one sees no movement.
class CursorTrail : public QWidget
{
  Q_OBJECT
public:
  explicit CursorTrail(QWidget *parent = nullptr);

  //! Shows the trail now (tests).
  void trigger();

  //! Turns it on or off and sets its color.
  void configure(bool enabled, const QColor &color);

protected:
  void paintEvent(QPaintEvent *event) override;

private:
  void poll();

  struct Sample
  {
    qint64 ms;
    QPointF pos;
  };

  QTimer *m_timer;
  QElapsedTimer m_clock;
  ShakeDetector m_detector;
  std::deque<Sample> m_samples;
  qint64 m_shownAt = -1;
  QColor m_color;
};

} // namespace deskflow::fileshare
