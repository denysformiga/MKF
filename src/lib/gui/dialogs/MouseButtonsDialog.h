/*
 * MKF -- Mouse, Keyboard & Files
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QDialog>

#include <array>

class QCheckBox;
class QComboBox;
class QKeySequenceEdit;
class QLabel;

//! MKF: choose what each extra mouse button does
/*!
Pressing a button over the dialog tells which row it is. Saving writes the
settings; the caller restarts the core so it reads them.
*/
class MouseButtonsDialog : public QDialog
{
  Q_OBJECT

public:
  explicit MouseButtonsDialog(QWidget *parent = nullptr);
  ~MouseButtonsDialog() override;

  //! A button was pressed over the dialog (ButtonID, or 1 for the left one)
  void showPressed(int button);

  void accept() override;

private:
  struct Row
  {
    QLabel *name = nullptr;
    QComboBox *action = nullptr;
    QWidget *customRow = nullptr;
    QKeySequenceEdit *keys = nullptr;
    QCheckBox *win = nullptr;
  };

  std::array<Row, 4> m_rows; //!< buttons 2 to 5
  QLabel *m_pressed = nullptr;
};
