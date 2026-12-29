/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/CursorTrail.h"

#include <QCursor>
#include <QGuiApplication>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QTimer>

#include <algorithm>

namespace deskflow::fileshare {

namespace {

constexpr int kPollMs = 16;
constexpr qint64 kShowMs = 1600;  //!< how long the trail stays after a shake
constexpr qint64 kTrailMs = 450;  //!< how much of the path is drawn
constexpr qint64 kFadeMs = 400;   //!< the end of the showing time fades out

} // namespace

CursorTrail::CursorTrail(QWidget *parent)
    : QWidget(
          parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus |
                      Qt::WindowTransparentForInput | Qt::NoDropShadowWindowHint
      ),
      m_timer(new QTimer(this))
{
  setAttribute(Qt::WA_TranslucentBackground);
  setAttribute(Qt::WA_ShowWithoutActivating);
  setAttribute(Qt::WA_TransparentForMouseEvents);
  setAttribute(Qt::WA_MacAlwaysShowToolWindow);
  m_clock.start();
  m_color = QColor(46, 124, 221); // the blue of the MKF icon
  connect(m_timer, &QTimer::timeout, this, &CursorTrail::poll);
  m_timer->start(kPollMs);
}

void CursorTrail::trigger()
{
  m_shownAt = m_clock.elapsed();
  if (QScreen *screen = QGuiApplication::screenAt(QCursor::pos()); screen != nullptr)
    setGeometry(screen->geometry());
  show();
  raise();
}

void CursorTrail::configure(bool enabled, const QColor &color)
{
  if (color.isValid())
    m_color = color;
  if (!enabled) {
    m_timer->stop();
    m_samples.clear();
    m_shownAt = -1;
    hide();
  } else if (!m_timer->isActive()) {
    m_timer->start(kPollMs);
  }
}

void CursorTrail::poll()
{
  const qint64 now = m_clock.elapsed();
  const QPointF pos = QCursor::pos();
  if (m_samples.empty() || m_samples.back().pos != pos)
    m_samples.push_back({now, pos});
  while (!m_samples.empty() && now - m_samples.front().ms > kTrailMs)
    m_samples.pop_front();

  if (m_shownAt < 0) {
    if (m_detector.add(now, pos.x(), pos.y()))
      trigger();
    return;
  }
  if (now - m_shownAt > kShowMs) {
    m_shownAt = -1;
    hide();
    return;
  }
  // the pointer may have gone to another screen meanwhile
  if (!geometry().contains(pos.toPoint())) {
    if (QScreen *screen = QGuiApplication::screenAt(pos.toPoint()); screen != nullptr)
      setGeometry(screen->geometry());
  }
  update();
}

void CursorTrail::paintEvent(QPaintEvent *)
{
  if (m_shownAt < 0 || m_samples.empty())
    return;
  const qint64 now = m_clock.elapsed();
  const qint64 shown = now - m_shownAt;
  const double fade = shown > kShowMs - kFadeMs ? double(kShowMs - shown) / kFadeMs : 1.0;
  if (fade <= 0)
    return;

  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing);
  const QPointF origin = geometry().topLeft();
  const QColor accent = m_color;

  // the trail: thicker and more opaque towards the pointer
  for (size_t i = 1; i < m_samples.size(); ++i) {
    const double age = double(now - m_samples[i].ms) / kTrailMs;
    const double strength = std::clamp(1.0 - age, 0.0, 1.0) * fade;
    QColor color = accent;
    color.setAlphaF(0.85 * strength);
    painter.setPen(QPen(color, 4 + 14 * strength, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawLine(m_samples[i - 1].pos - origin, m_samples[i].pos - origin);
  }

  // a ring around the pointer
  const QPointF here = QPointF(QCursor::pos()) - origin;
  QColor ring = accent;
  ring.setAlphaF(0.9 * fade);
  painter.setPen(QPen(ring, 4));
  painter.setBrush(Qt::NoBrush);
  const double radius = 28 + 14 * (1.0 - fade);
  painter.drawEllipse(here, radius, radius);
}

} // namespace deskflow::fileshare
