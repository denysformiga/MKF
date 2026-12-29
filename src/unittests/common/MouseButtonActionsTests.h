/*
 * MKF -- Mouse, Keyboard & Files
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include <QTest>

class MouseButtonActionsTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void copyUsesTheCommandKeyOfEachSystem();
  void customShortcutIsPackedAndTranslated();
  void everyActionPressesSomething();
};
