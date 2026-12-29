/*
 * MKF -- Mouse, Keyboard & Files
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QColor>
#include <QDialog>
#include <QList>
#include <QString>

class QCheckBox;
class QPushButton;

//! MKF: every feature MKF adds, with its switch or option
/*!
Saving writes the settings; the caller restarts the core so it reads them.
*/
class MkfSettingsDialog : public QDialog
{
  Q_OBJECT

public:
  explicit MkfSettingsDialog(QWidget *parent = nullptr);

  //! True when the mouse buttons window saved something
  bool buttonsChanged() const
  {
    return m_buttonsChanged;
  }

  void accept() override;

private:
  struct Toggle
  {
    QString key;
    QCheckBox *box;
  };

  void showColor(const QColor &color);
  void forgetPhones();

  QList<Toggle> m_toggles;
  QColor m_color;
  QPushButton *m_colorButton = nullptr;
  QPushButton *m_forget = nullptr;
  bool m_buttonsChanged = false;
};
