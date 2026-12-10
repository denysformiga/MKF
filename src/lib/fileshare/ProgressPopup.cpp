/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/ProgressPopup.h"

#include <QCursor>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace deskflow::fileshare {

ProgressPopup::ProgressPopup(QWidget *parent)
    : QWidget(
          parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus
      ),
      m_title(new QLabel(this)),
      m_detail(new QLabel(this)),
      m_bar(new QProgressBar(this)),
      m_cancel(new QPushButton(QStringLiteral("Cancelar"), this)),
      m_hideTimer(new QTimer(this))
{
  setAttribute(Qt::WA_ShowWithoutActivating);
  setAttribute(Qt::WA_MacAlwaysShowToolWindow);
  setObjectName(QStringLiteral("fileSharePopup"));
  setStyleSheet(QStringLiteral(
      "#fileSharePopup { background: palette(window); border: 1px solid palette(mid); border-radius: 8px; }"
  ));
  setFixedWidth(360);

  QFont titleFont = m_title->font();
  titleFont.setBold(true);
  m_title->setFont(titleFont);
  m_title->setWordWrap(true);
  m_detail->setWordWrap(true);
  m_bar->setRange(0, 1000);
  m_bar->setTextVisible(false);
  m_bar->setFixedHeight(8);

  auto *buttons = new QHBoxLayout;
  buttons->addStretch();
  buttons->addWidget(m_cancel);

  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(14, 12, 14, 12);
  layout->setSpacing(6);
  layout->addWidget(m_title);
  layout->addWidget(m_bar);
  layout->addWidget(m_detail);
  layout->addLayout(buttons);

  m_hideTimer->setSingleShot(true);
  connect(m_hideTimer, &QTimer::timeout, this, &QWidget::hide);
  connect(m_cancel, &QPushButton::clicked, this, &ProgressPopup::cancelRequested);
}

QString ProgressPopup::formatBytes(qint64 bytes)
{
  static const QLocale locale(QLocale::Portuguese, QLocale::Brazil);
  return locale.formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}

void ProgressPopup::placeOnScreen()
{
  adjustSize();
  QScreen *screen = QGuiApplication::screenAt(QCursor::pos());
  if (screen == nullptr)
    screen = QGuiApplication::primaryScreen();
  if (screen == nullptr)
    return;
  const QRect area = screen->availableGeometry();
  move(area.right() - width() - 16, area.bottom() - height() - 16);
}

void ProgressPopup::showProgress(const QString &title)
{
  m_hideTimer->stop();
  m_title->setText(title);
  m_detail->setText(QStringLiteral("Conectando…"));
  m_detail->show();
  m_bar->setValue(0);
  m_bar->show();
  m_cancel->show();
  m_clock.restart();
  m_lastBytes = 0;
  m_lastMs = 0;
  m_speed = 0;
  placeOnScreen();
  show();
  raise();
}

void ProgressPopup::updateProgress(qint64 bytesDone, qint64 bytesTotal, int filesDone, int filesTotal)
{
  const qint64 now = m_clock.elapsed();
  if (now - m_lastMs >= 500) {
    const double instant = double(bytesDone - m_lastBytes) * 1000.0 / double(std::max<qint64>(1, now - m_lastMs));
    m_speed = m_speed <= 0 ? instant : m_speed * 0.6 + instant * 0.4;
    m_lastMs = now;
    m_lastBytes = bytesDone;
  }

  if (bytesTotal > 0)
    m_bar->setValue(int(bytesDone * 1000 / bytesTotal));

  QString detail = QStringLiteral("%1 de %2").arg(formatBytes(bytesDone), formatBytes(bytesTotal));
  if (filesTotal > 1)
    detail += QStringLiteral(" · arquivo %1 de %2").arg(std::min(filesDone + 1, filesTotal)).arg(filesTotal);
  if (m_speed > 0) {
    detail += QStringLiteral(" · %1/s").arg(formatBytes(qint64(m_speed)));
    const qint64 remaining = bytesTotal - bytesDone;
    if (remaining > 0 && now > 2000) {
      const qint64 seconds = qint64(double(remaining) / m_speed);
      if (seconds >= 60)
        detail += QStringLiteral(" · faltam %1 min").arg((seconds + 59) / 60);
      else
        detail += QStringLiteral(" · faltam %1 s").arg(std::max<qint64>(1, seconds));
    }
  }
  m_detail->setText(detail);
}

void ProgressPopup::showMessage(const QString &title, const QString &detail, int hideAfterMs)
{
  m_title->setText(title);
  m_detail->setText(detail);
  m_detail->setVisible(!detail.isEmpty());
  m_bar->hide();
  m_cancel->hide();
  placeOnScreen();
  show();
  raise();
  if (hideAfterMs > 0)
    m_hideTimer->start(hideAfterMs);
  else
    m_hideTimer->stop();
}

} // namespace deskflow::fileshare
