/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/Platform.h"

#include "base/Log.h"
#include "common/FileShareHooks.h"

#include <QDir>
#include <QRegularExpression>
#include <QTimer>
#include <QProcess>
#include <QStandardPaths>

#import <IOKit/IOKitLib.h>
#import <IOKit/ps/IOPSKeys.h>
#import <IOKit/ps/IOPowerSources.h>

#include <atomic>
#include <memory>

#import <AppKit/AppKit.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#import <ApplicationServices/ApplicationServices.h>

namespace deskflow::fileshare::platform {

namespace {

PasteRequestHandler g_handler;
CFMachPortRef g_tap = nullptr;
CFRunLoopSourceRef g_source = nullptr;
bool g_swallowVUp = false;

constexpr CGKeyCode kKeyV = 9; // kVK_ANSI_V
NSString *const kFinderBundleId = @"com.apple.finder";

bool finderIsFrontmost()
{
  @autoreleasepool {
    NSRunningApplication *app = [[NSWorkspace sharedWorkspace] frontmostApplication];
    return app != nil && [app.bundleIdentifier isEqualToString:kFinderBundleId];
  }
}

//! True when the keyboard focus is on a text box (renaming a file, the search
//! field, ...), where the paste shortcut must paste text as usual.
bool focusIsTextInput()
{
  bool text = false;
  AXUIElementRef systemWide = AXUIElementCreateSystemWide();
  AXUIElementSetMessagingTimeout(systemWide, 0.25f);
  CFTypeRef focused = nullptr;
  if (AXUIElementCopyAttributeValue(systemWide, kAXFocusedUIElementAttribute, &focused) == kAXErrorSuccess &&
      focused != nullptr) {
    CFTypeRef role = nullptr;
    if (AXUIElementCopyAttributeValue((AXUIElementRef)focused, kAXRoleAttribute, &role) ==
            kAXErrorSuccess &&
        role != nullptr) {
      if (CFGetTypeID(role) == CFStringGetTypeID()) {
        const auto roleName = (CFStringRef)role;
        text = CFStringCompare(roleName, kAXTextFieldRole, 0) == kCFCompareEqualTo ||
               CFStringCompare(roleName, kAXTextAreaRole, 0) == kCFCompareEqualTo ||
               CFStringCompare(roleName, kAXComboBoxRole, 0) == kCFCompareEqualTo;
      }
      CFRelease(role);
    }
    CFRelease(focused);
  }
  CFRelease(systemWide);
  return text;
}

CGEventRef tapCallback(CGEventTapProxy, CGEventType type, CGEventRef event, void *)
{
  if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
    if (g_tap != nullptr)
      CGEventTapEnable(g_tap, true);
    return event;
  }
  if (type != kCGEventKeyDown && type != kCGEventKeyUp)
    return event;
  if (static_cast<std::uintptr_t>(CGEventGetIntegerValueField(event, kCGEventSourceUserData)) ==
      hooks::kInjectedMarker)
    return event;
  if (static_cast<CGKeyCode>(CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode)) != kKeyV)
    return event;

  if (type == kCGEventKeyUp) {
    if (g_swallowVUp) {
      g_swallowVUp = false;
      return nullptr;
    }
    return event;
  }
  if (CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat) != 0)
    return g_swallowVUp ? nullptr : event;

  const CGEventFlags flags = CGEventGetFlags(event);
  const CGEventFlags otherModifiers = kCGEventFlagMaskShift | kCGEventFlagMaskAlternate | kCGEventFlagMaskControl;
  if ((flags & kCGEventFlagMaskCommand) == 0 || (flags & otherModifiers) != 0)
    return event;
  if (!finderIsFrontmost() || focusIsTextInput())
    return event;
  if (!g_handler || !g_handler(PasteTarget{}))
    return event;

  g_swallowVUp = true;
  return nullptr;
}

void postPasteKeys()
{
  CGEventSourceRef source = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
  for (const bool down : {true, false}) {
    CGEventRef event = CGEventCreateKeyboardEvent(source, kKeyV, down);
    CGEventSetFlags(event, kCGEventFlagMaskCommand);
    CGEventSetIntegerValueField(event, kCGEventSourceUserData, static_cast<int64_t>(hooks::kInjectedMarker));
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
  }
  if (source != nullptr)
    CFRelease(source);
}

} // namespace

int secondsSinceInput()
{
  // not reported from the Mac: injected input and declared activity would keep
  // both computers awake for each other
  return -1;
}

void declareUserActivity()
{
  static IOPMAssertionID assertion = kIOPMNullAssertionID;
  IOPMAssertionDeclareUserActivity(CFSTR("MKF: in use on the other computer"), kIOPMUserActiveLocal, &assertion);
}

bool pasteShortcutWatched()
{
  return g_tap != nullptr && CGEventTapIsEnabled(g_tap);
}

void init(PasteRequestHandler handler)
{
  g_handler = std::move(handler);

  // the core is a background process: show the progress panel without a Dock icon
  [[NSApplication sharedApplication] setActivationPolicy:NSApplicationActivationPolicyAccessory];

  const CGEventMask mask = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp);
  g_tap = CGEventTapCreate(
      kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, mask, tapCallback, nullptr
  );
  if (g_tap == nullptr) {
    LOG_WARN("file share: cannot watch the paste shortcut, check the Accessibility permission of MKF");
    return;
  }
  g_source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, g_tap, 0);
  CFRunLoopAddSource(CFRunLoopGetMain(), g_source, kCFRunLoopCommonModes);
  CGEventTapEnable(g_tap, true);
}

void shutdown()
{
  if (g_tap != nullptr) {
    CGEventTapEnable(g_tap, false);
    if (g_source != nullptr) {
      CFRunLoopRemoveSource(CFRunLoopGetMain(), g_source, kCFRunLoopCommonModes);
      CFRelease(g_source);
      g_source = nullptr;
    }
    CFRelease(g_tap);
    g_tap = nullptr;
  }
  g_handler = nullptr;
}

quint64 clipboardChangeCount()
{
  @autoreleasepool {
    return static_cast<quint64>([[NSPasteboard generalPasteboard] changeCount]);
  }
}

ClipboardContent clipboardContent()
{
  ClipboardContent content;
  @autoreleasepool {
    NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
    NSArray<NSPasteboardType> *types = pasteboard.types;
    // password managers mark what they copy (nspasteboard.org)
    if ([types containsObject:@"org.nspasteboard.ConcealedType"] ||
        [types containsObject:@"org.nspasteboard.TransientType"] ||
        [types containsObject:@"org.nspasteboard.AutoGeneratedType"])
      return content;

    NSArray *urls = [pasteboard readObjectsForClasses:@[ [NSURL class] ]
                                              options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    for (NSURL *url in urls) {
      NSURL *fileUrl = [url filePathURL];
      if (fileUrl != nil && fileUrl.path != nil)
        content.files.append(QString::fromNSString(fileUrl.path));
    }
    if (!content.files.isEmpty())
      return content;

    if (NSString *text = [pasteboard stringForType:NSPasteboardTypeString]; text.length > 0) {
      content.text = QString::fromNSString(text).left(1024 * 1024);
      return content;
    }

    if (NSData *png = [pasteboard dataForType:NSPasteboardTypePNG]; png.length > 0) {
      content.png = QByteArray(static_cast<const char *>(png.bytes), static_cast<qsizetype>(png.length));
    } else if (NSData *tiff = [pasteboard dataForType:NSPasteboardTypeTIFF]; tiff.length > 0) {
      NSBitmapImageRep *image = [NSBitmapImageRep imageRepWithData:tiff];
      NSData *converted = [image representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
      if (converted.length > 0)
        content.png = QByteArray(static_cast<const char *>(converted.bytes), static_cast<qsizetype>(converted.length));
    }
  }
  return content;
}

quint64 writeClipboardFiles(const QStringList &paths)
{
  @autoreleasepool {
    NSMutableArray *urls = [NSMutableArray array];
    for (const auto &path : paths)
      [urls addObject:[NSURL fileURLWithPath:path.toNSString()]];
    NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
    [pasteboard clearContents];
    [pasteboard writeObjects:urls];
    hooks::receivedClipboardCount() = [pasteboard changeCount];
    return static_cast<quint64>([pasteboard changeCount]);
  }
}

void sendPaste(const PasteTarget &)
{
  if (finderIsFrontmost()) {
    postPasteKeys();
    return;
  }
  @autoreleasepool {
    NSRunningApplication *finder =
        [[NSRunningApplication runningApplicationsWithBundleIdentifier:kFinderBundleId] firstObject];
    [finder activateWithOptions:NSApplicationActivateAllWindows];
  }
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
    postPasteKeys();
  });
}

QString stagingRoot()
{
  return QDir::cleanPath(
      QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/MKF/incoming")
  );
}

QString pasteShortcutText()
{
  return QStringLiteral("⌘V");
}

QString downloadsDir()
{
  return QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
}

quint64 writeClipboardText(const QString &text)
{
  @autoreleasepool {
    NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
    [pasteboard clearContents];
    [pasteboard setString:text.toNSString() forType:NSPasteboardTypeString];
    hooks::receivedClipboardCount() = [pasteboard changeCount];
    return static_cast<quint64>([pasteboard changeCount]);
  }
}

QString osName()
{
  return QStringLiteral("macos");
}

namespace {
std::atomic<bool> g_shuttingDown{false};
}

void watchPower(std::function<void(const QString &state)> callback)
{
  auto shared = std::make_shared<std::function<void(const QString &)>>(std::move(callback));
  NSNotificationCenter *center = [[NSWorkspace sharedWorkspace] notificationCenter];
  [center addObserverForName:NSWorkspaceWillSleepNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification *) {
                    (*shared)(QStringLiteral("sleep"));
                  }];
  [center addObserverForName:NSWorkspaceDidWakeNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification *) {
                    (*shared)(QStringLiteral("resume"));
                  }];
  [center addObserverForName:NSWorkspaceWillPowerOffNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification *) {
                    g_shuttingDown = true;
                    (*shared)(QStringLiteral("shutdown"));
                  }];
}

QStringList powerActions()
{
  return {QStringLiteral("sleep")};
}

bool requestPower(const QString &action)
{
  if (action != QStringLiteral("sleep"))
    return false;
  if (qEnvironmentVariableIsSet("MKF_POWER_DRY_RUN")) {
    LOG_INFO("file share: would sleep now (dry run)");
    return true;
  }
  // a moment later, so that the phone gets the answer
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1500 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
    QProcess::startDetached(QStringLiteral("/usr/bin/pmset"), {QStringLiteral("sleepnow")});
  });
  return true;
}

bool systemShuttingDown()
{
  return g_shuttingDown;
}

QString macAddressOf(const QString &)
{
  return {};
}

namespace {

// lid closed sleep can only be turned off by root; this rule allows exactly that
const QString kLidRule = QStringLiteral("/etc/sudoers.d/mkf-lid");
// set while it is MKF that turned sleep off, so it is turned back on even after a crash
NSString *const kLidOurs = @"mkfSleepDisabled";

bool g_lidWanted = false;
bool g_lidAsked = false;
QTimer *g_lidTimer = nullptr;

bool onAcPower()
{
  CFTypeRef info = IOPSCopyPowerSourcesInfo();
  if (info == nullptr)
    return false;
  CFStringRef source = IOPSGetProvidingPowerSourceType(info);
  const bool ac = source != nullptr && CFStringCompare(source, CFSTR(kIOPMACPowerKey), 0) == kCFCompareEqualTo;
  CFRelease(info);
  return ac;
}

bool lidClosed()
{
  const io_service_t root = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching("IOPMrootDomain"));
  if (root == 0)
    return false;
  CFTypeRef value = IORegistryEntryCreateCFProperty(root, CFSTR("AppleClamshellState"), kCFAllocatorDefault, 0);
  IOObjectRelease(root);
  if (value == nullptr)
    return false;
  const bool closed = CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)value);
  CFRelease(value);
  return closed;
}

bool sleepAlreadyDisabled()
{
  QProcess pmset;
  pmset.start(QStringLiteral("/usr/bin/pmset"), {QStringLiteral("-g")});
  pmset.waitForFinished(5000);
  static const QRegularExpression disabled(QStringLiteral("SleepDisabled\\s+1"));
  return disabled.match(QString::fromUtf8(pmset.readAllStandardOutput())).hasMatch();
}

bool setSleepDisabled(bool disabled)
{
  const int code = QProcess::execute(
      QStringLiteral("/usr/bin/sudo"), {QStringLiteral("-n"), QStringLiteral("/usr/bin/pmset"), QStringLiteral("-a"),
                                        QStringLiteral("disablesleep"),
                                        disabled ? QStringLiteral("1") : QStringLiteral("0")}
  );
  return code == 0;
}

void updateLid();

void askForLidRule()
{
  const QString user = QString::fromNSString(NSUserName());
  static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9._-]+$"));
  if (!safe.match(user).hasMatch()) {
    LOG_WARN("file share: cannot keep this Mac awake with the lid closed, unusual user name");
    return;
  }
  const QString rule =
      user + QStringLiteral(" ALL=(root) NOPASSWD: /usr/bin/pmset -a disablesleep 0, /usr/bin/pmset -a disablesleep 1");
  const QString shell = QStringLiteral("t=$(mktemp) && printf '%s\\n' '") + rule +
                        QStringLiteral("' > \"$t\" && /usr/sbin/visudo -cf \"$t\" && "
                                       "/usr/bin/install -m 0440 -o root -g wheel \"$t\" ") +
                        kLidRule + QStringLiteral("; s=$?; rm -f \"$t\"; exit $s");
  QString quoted = shell;
  quoted.replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('"'), QStringLiteral("\\\""));
  const QString script = QStringLiteral("do shell script \"%1\" with prompt \"%2\" with administrator privileges")
                             .arg(
                                 quoted,
                                 QStringLiteral("O MKF quer manter este Mac acordado com a tampa fechada, quando "
                                                "estiver na tomada. A senha cria uma regra que só permite desligar e "
                                                "religar o repouso.")
                             );
  auto *process = new QProcess;
  QObject::connect(process, &QProcess::finished, process, [process](int code) {
    LOG_INFO("file share: lid closed permission %s", code == 0 ? "granted" : "not granted");
    process->deleteLater();
    updateLid();
  });
  process->start(QStringLiteral("/usr/bin/osascript"), {QStringLiteral("-e"), script});
}

void updateLid()
{
  NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
  const bool ours = [defaults boolForKey:kLidOurs];
  const bool wanted = g_lidWanted && onAcPower();
  if (wanted && !ours) {
    if (!QFile::exists(kLidRule)) {
      if (!g_lidAsked) {
        g_lidAsked = true;
        askForLidRule();
      }
    } else if (!sleepAlreadyDisabled() && setSleepDisabled(true)) {
      // not ours if another app had already turned sleep off
      [defaults setBool:YES forKey:kLidOurs];
      LOG_INFO("file share: this Mac now stays awake with the lid closed");
    }
  } else if (!wanted && ours && setSleepDisabled(false)) {
    [defaults removeObjectForKey:kLidOurs];
    LOG_INFO("file share: this Mac sleeps with the lid closed again");
    // unplugged with the lid already closed: nothing else would put it to sleep
    if (g_lidWanted && lidClosed())
      requestPower(QStringLiteral("sleep"));
  }
}

} // namespace

void setLidAwake(bool wanted)
{
  if (!wanted && !g_lidWanted && g_lidTimer != nullptr)
    g_lidAsked = false;
  g_lidWanted = wanted;
  if (g_lidTimer == nullptr) {
    g_lidTimer = new QTimer;
    QObject::connect(g_lidTimer, &QTimer::timeout, g_lidTimer, [] { updateLid(); });
    g_lidTimer->start(10000);
  }
  updateLid();
}

void removeSendTo()
{
}

void installSendTo(const QString &)
{
}

void runAsUser(const std::function<void()> &work)
{
  work();
}

int runUserProgram(const QString &program, const QStringList &arguments, int timeoutMs)
{
  QProcess process;
  process.start(program, arguments);
  if (!process.waitForStarted(5000))
    return -1;
  if (!process.waitForFinished(timeoutMs)) {
    process.kill();
    process.waitForFinished(2000);
    return -1;
  }
  return process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
}

} // namespace deskflow::fileshare::platform
