/*
 * MKF -- Mouse, Keyboard & Files
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "MouseButtonActionsTests.h"

#include "common/MouseButtonActions.h"

namespace buttons = mkf::buttons;

void MouseButtonActionsTests::copyUsesTheCommandKeyOfEachSystem()
{
  QCOMPARE(buttons::shortcut(buttons::Copy, false).key, KeyID('c'));
  QCOMPARE(buttons::shortcut(buttons::Copy, false).mods, KeyModifierControl);
  QCOMPARE(buttons::shortcut(buttons::Copy, true).mods, KeyModifierSuper);
}

void MouseButtonActionsTests::customShortcutIsPackedAndTranslated()
{
  const auto action = buttons::custom(buttons::kCtrl | buttons::kShift, 'k');

  const auto windows = buttons::shortcut(action, false);
  QCOMPARE(windows.key, KeyID('K'));
  QCOMPARE(windows.mods, KeyModifierControl | KeyModifierShift);

  const auto mac = buttons::shortcut(action, true);
  QCOMPARE(mac.mods, KeyModifierSuper | KeyModifierShift);

  // special keys keep their id
  QCOMPARE(buttons::shortcut(buttons::custom(buttons::kAlt, kKeyF12), false).key, kKeyF12);
}

void MouseButtonActionsTests::everyActionPressesSomething()
{
  for (uint32_t action = buttons::Copy; action < buttons::ActionCount; ++action) {
    QVERIFY2(buttons::shortcut(action, false).key != 0, qPrintable(QString::number(action)));
    QVERIFY2(buttons::shortcut(action, true).key != 0, qPrintable(QString::number(action)));
  }
  QCOMPARE(buttons::shortcut(buttons::Default, false).key, KeyID(0));
  QCOMPARE(buttons::shortcut(buttons::Nothing, false).key, KeyID(0));
}

QTEST_MAIN(MouseButtonActionsTests)
