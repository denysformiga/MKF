/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2024 Chris Rizzitello <sithord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2024 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2008 Volker Lanz <vl@fidra.de>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "common/Constants.h"
#include "common/ExitCodes.h"
#include "common/I18N.h"
#include "common/PlatformInfo.h"
#include "common/UrlConstants.h"
#include "common/VersionInfo.h"
#include "gui/Diagnostic.h"
#include "gui/MainWindow.h"
#include "gui/Messages.h"
#include "gui/SendToPhone.h"
#include "gui/StyleUtils.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCommandLineParser>
#include <QDesktopServices>
#include <QLocalSocket>
#include <QOperatingSystemVersion>
#include <QPushButton>
#include <QMessageBox>
#include <QSharedMemory>
#include <QTimer>
#include <QUrl>

#if defined(Q_OS_MACOS)
#include "gui/OSXHelpers.h"
#include <Carbon/Carbon.h>
#include <cstdlib>
#endif

#if defined(Q_OS_UNIX) && defined(QT_DEBUG)
#include <QLoggingCategory>
#endif

#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
#include "platform/XDGPortalRegistry.h"
#endif

using namespace deskflow::gui;

#if defined(Q_OS_MACOS)
bool checkMacAssistiveDevices();
bool waitForMacPermission();
#endif

const static auto kHeader = QStringLiteral("%1: %2\n").arg(kAppName, kDisplayVersion);

int main(int argc, char *argv[])
{
  // Explorer's Send To > "Celular (MKF)": hand the files to the core and quit
  if (argc >= 2 && qstrcmp(argv[1], "--send-to-phone") == 0) {
    QCoreApplication request(argc, argv);
    return requestSendToPhone(QCoreApplication::arguments().mid(2)) ? 0 : 1;
  }

  // the core asks whether to pair a phone: --pair-dialog <phone> <code> <computer>
  // exit code 0 = pair, 2 = refuse
  if (argc >= 5 && qstrcmp(argv[1], "--pair-dialog") == 0) {
    QApplication dialogApp(argc, argv);
    const QStringList arguments = QCoreApplication::arguments();
    QMessageBox box(
        QMessageBox::Question, kAppName,
        QStringLiteral("Parear o celular \"%1\" com %3?\n\nConfira se o código no celular é:\n\n%2")
            .arg(arguments.at(2), arguments.at(3), arguments.at(4)),
        QMessageBox::Yes | QMessageBox::No
    );
    box.button(QMessageBox::Yes)->setText(QStringLiteral("Parear"));
    box.button(QMessageBox::No)->setText(QStringLiteral("Recusar"));
    box.setDefaultButton(QMessageBox::No);
    box.setWindowFlag(Qt::WindowStaysOnTopHint);
#if defined(Q_OS_MACOS)
    forceAppActive();
#endif
    box.show();
    box.raise();
    box.activateWindow();
    return box.exec() == QMessageBox::Yes ? 0 : 2;
  }

#if defined(Q_OS_UNIX) && defined(QT_DEBUG)
  // Fixes Fedora bug where qDebug() messages aren't printed.
  QLoggingCategory::setFilterRules(QStringLiteral("*.debug=true\nqt.*=false"));
#endif

#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
  if (QT_VERSION < QT_VERSION_CHECK(6, 10, 0))
    deskflow::platform::setAppId();
#endif

  QCoreApplication::setApplicationName(kAppName);
  QCoreApplication::setOrganizationName(kAppName);
  QCoreApplication::setApplicationVersion(kVersion);
  QCoreApplication::setOrganizationDomain(kOrgDomain); // used in prefix, can't be a url
  QGuiApplication::setDesktopFileName(kRevFqdnName);

  QApplication app(argc, argv);

  // Ensure the I18N object is made before strings
  QTextStream(stdout) << "initial language: " << I18N::currentLanguage() << '\n';

  // Add Command Line Options
  auto helpOption = QCommandLineOption({"h", "help"}, "Display Help on the command line");
  auto versionOption = QCommandLineOption({"v", "version"}, "Display version information");
  auto resetOption = QCommandLineOption("reset", "Reset all settings");

  QCommandLineParser parser;
  parser.setSingleDashWordOptionMode(QCommandLineParser::ParseAsLongOptions);
  parser.addOption(helpOption);
  parser.addOption(versionOption);
  parser.addOption(resetOption);
  parser.parse(QCoreApplication::arguments());

  if (!parser.errorText().isEmpty()) {
    qCritical().noquote() << parser.errorText() << "\nUse --help for more information.";
    return s_exitArgs;
  }

  if (parser.isSet(helpOption)) {
    QTextStream(stdout) << kHeader << QStringLiteral("  %1\n\n").arg(kAppDescription)
                        << parser.helpText().replace(QApplication::applicationFilePath(), kAppId);
    return s_exitSuccess;
  }

  if (parser.isSet(versionOption)) {
    QTextStream(stdout) << kHeader << kCopyright << Qt::endl;
    return s_exitSuccess;
  }

  const auto shmId = QStringLiteral("%1-gui").arg(kAppId);
  // Create a shared memory segment with a unique key
  // This is to prevent a new instance from running if one is already running
  QSharedMemory sharedMemory(shmId);

  // Attempt to attach first and detach in order to clean up stale shm chunks
  // This can happen if the previous instance was killed or crashed
  if (sharedMemory.attach())
    sharedMemory.detach();

  // If we can create 1 byte of SHM we are the only instance
  if (!sharedMemory.create(1)) {
    // Ping the running instance to have it show itself
    QLocalSocket socket;
    socket.connectToServer(shmId, QLocalSocket::ReadOnly);
    if (!socket.waitForConnected()) {
      // If we can't connect to the other instance tell the user its running.
      // This should never happen but just incase we should show something
      QMessageBox::information(nullptr, kAppName, QObject::tr("%1 is already running").arg(kAppName));
    }
    socket.disconnectFromServer();
    return s_exitDuplicate;
  }

  if (!deskflow::platform::isMac() && qEnvironmentVariable("XDG_CURRENT_DESKTOP") != QLatin1String("KDE")) {
    QApplication::setStyle("fusion");
  }

  // Sets the fallback icon path and fallback theme
  updateIconTheme();

  qInstallMessageHandler(deskflow::gui::messages::messageHandler);
  qInfo("%s v%s", kAppName, kDisplayVersion);

#if defined(Q_OS_MACOS)

  if (app.applicationDirPath().startsWith("/Volumes/")) {
    QString msgBody = QStringLiteral(
        "Please drag %1 to the Applications folder, "
        "and open it from there."
    );
    QMessageBox::information(nullptr, kAppName, msgBody.arg(kAppName));
    return 1;
  }

  if (!checkMacAssistiveDevices() && !waitForMacPermission()) {
    return 1;
  }
  registerSendToPhoneService();
#endif

  // --no-reset
  if (parser.isSet(resetOption)) {
    diagnostic::clearSettings(false);
  }

  MainWindow mainWindow;
  mainWindow.open();

  return QApplication::exec();
}

#if defined(Q_OS_MACOS)
bool checkMacAssistiveDevices()
{
  // new in mavericks, applications are trusted individually
  // with use of the accessibility api. this call will show a
  // prompt which can show the security/privacy/accessibility
  // tab, with a list of allowed applications. deskflow should
  // show up there automatically, but will be unchecked.

  if (AXIsProcessTrusted()) {
    return true;
  }

  const void *keys[] = {kAXTrustedCheckOptionPrompt};
  const void *trueValue[] = {kCFBooleanTrue};
  CFDictionaryRef options = CFDictionaryCreate(nullptr, keys, trueValue, 1, nullptr, nullptr);

  bool result = AXIsProcessTrustedWithOptions(options);
  CFRelease(options);
  return result;
}

// MKF may not control the Mac yet: say where to allow it instead of closing
// without a word, and go on as soon as it is allowed.
bool waitForMacPermission()
{
  // macOS 27.3 moved apps like this one out of the Accessibility list
  const bool newPane =
      QOperatingSystemVersion::current() >= QOperatingSystemVersion(QOperatingSystemVersion::MacOS, 27, 3);
  const QString control =
      newPane ? QStringLiteral(
                    "\"Ignorar Proteção do Sistema e dos Apps\" (System & App Protection Override): "
                    "clique em +, escolha o %1 e ligue \"Controlar Todo o Mac e Todos os Apps\"."
                )
              : QStringLiteral("\"Acessibilidade\" (Accessibility): ligue o %1.");
  const QString steps = QStringLiteral(
                            "Em Ajustes do Sistema → Privacidade e Segurança:\n\n"
                            "1. %2\n\n"
                            "2. \"Monitoramento de Entrada\" (Input Monitoring): adicione o %1 e ligue a chave.\n\n"
                            "Se o %1 já aparece ligado e esta mensagem continua, a permissão é de uma versão "
                            "antiga: remova-o com − e adicione de novo."
  )
                            .arg(kAppName, control.arg(kAppName));

  while (true) {
    QMessageBox box(
        QMessageBox::Warning, kAppName,
        QStringLiteral("O %1 precisa da sua permissão para controlar este Mac.").arg(kAppName)
    );
    box.setInformativeText(steps);
    const auto *settings = box.addButton(QStringLiteral("Abrir Ajustes"), QMessageBox::ActionRole);
    box.addButton(QStringLiteral("Fechar"), QMessageBox::RejectRole);

    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &box, [&box] {
      if (AXIsProcessTrusted())
        box.done(QMessageBox::Ok);
    });
    poll.start(1000);
    forceAppActive();
    box.exec();

    if (AXIsProcessTrusted())
      return true;
    if (box.clickedButton() != settings)
      return false;
    QDesktopServices::openUrl(
        QUrl(QStringLiteral("x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility"))
    );
  }
}
#endif
