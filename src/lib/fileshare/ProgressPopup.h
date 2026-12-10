/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QElapsedTimer>
#include <QWidget>

class QLabel;
class QProgressBar;
class QPushButton;
class QTimer;

namespace deskflow::fileshare {

//! Small always-on-top panel in the corner of the screen that shows the
//! progress of a file paste coming from the other computer.
class ProgressPopup : public QWidget
{
  Q_OBJECT
public:
  explicit ProgressPopup(QWidget *parent = nullptr);

  void showProgress(const QString &title);
  void updateProgress(qint64 bytesDone, qint64 bytesTotal, int filesDone, int filesTotal);
  void showMessage(const QString &title, const QString &detail, int hideAfterMs);

  static QString formatBytes(qint64 bytes);

Q_SIGNALS:
  void cancelRequested();

private:
  void placeOnScreen();

  QLabel *m_title;
  QLabel *m_detail;
  QProgressBar *m_bar;
  QPushButton *m_cancel;
  QTimer *m_hideTimer;
  QElapsedTimer m_clock;
  qint64 m_lastBytes = 0;
  qint64 m_lastMs = 0;
  double m_speed = 0;
};

} // namespace deskflow::fileshare
