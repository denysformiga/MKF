/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/Platform.h"

#include "base/Log.h"
#include "common/FileShareHooks.h"

#include <QBuffer>
#include <QDir>
#include <QImage>
#include <QFileInfo>
#include <QMutex>

#include <algorithm>
#include <atomic>
#include <thread>
#include <cstring>
#include <cwchar>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>

#include <objbase.h>
#include <powrprof.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <userenv.h>
#include <wtsapi32.h>

namespace deskflow::fileshare::platform {

namespace {

PasteRequestHandler g_handler;
std::atomic<bool> g_swallowVUp{false};
HWND g_window = nullptr;
std::atomic<quint32> g_clipboardUpdates{0};
bool g_listening = false;
HWND g_powerWindow = nullptr;
std::function<void(const QString &)> g_powerCallback;

//! Window procedure of our message-only window: counts clipboard changes.
//! The clipboard sequence number alone is not reliable for the elevated core
//! started by the daemon, Deskflow itself relies on these notifications.
LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
  if (message == WM_CLIPBOARDUPDATE) {
    ++g_clipboardUpdates;
    return 0;
  }
  // only the hidden top level window gets these (message-only windows do not)
  if (message == WM_POWERBROADCAST && g_powerCallback) {
    if (wParam == PBT_APMSUSPEND)
      g_powerCallback(QStringLiteral("sleep"));
    else if (wParam == PBT_APMRESUMEAUTOMATIC)
      g_powerCallback(QStringLiteral("resume"));
    return TRUE;
  }
  if (message == WM_QUERYENDSESSION && g_powerCallback) {
    if ((lParam & ENDSESSION_LOGOFF) == 0)
      g_powerCallback(QStringLiteral("shutdown"));
    return TRUE;
  }
  return DefWindowProcW(hwnd, message, wParam, lParam);
}

bool classIs(HWND hwnd, const wchar_t *name)
{
  wchar_t className[128] = {0};
  return hwnd != nullptr && GetClassNameW(hwnd, className, 128) > 0 && wcscmp(className, name) == 0;
}

//! True when the foreground window is an Explorer window (or the desktop)
//! and the keyboard focus is on its list of files, not on a text box.
bool isExplorerFileView(HWND foreground)
{
  const bool explorer = classIs(foreground, L"CabinetWClass") || classIs(foreground, L"ExploreWClass") ||
                        classIs(foreground, L"Progman") || classIs(foreground, L"WorkerW");
  if (!explorer)
    return false;

  GUITHREADINFO info{};
  info.cbSize = sizeof(info);
  if (!GetGUIThreadInfo(GetWindowThreadProcessId(foreground, nullptr), &info) || info.hwndFocus == nullptr)
    return false;
  return classIs(info.hwndFocus, L"DirectUIHWND") || classIs(info.hwndFocus, L"SysListView32") ||
         classIs(info.hwndFocus, L"SysTreeView32") || classIs(info.hwndFocus, L"SHELLDLL_DefView");
}

bool keyDown(int vk)
{
  return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

//! Called from the Deskflow low level keyboard hook (core thread).
bool keyFilter(unsigned long vkCode, bool keyUp, std::uintptr_t extraInfo)
{
  if (extraInfo == hooks::kInjectedMarker || vkCode != 'V')
    return false;
  if (keyUp)
    return g_swallowVUp.exchange(false);

  if (!keyDown(VK_CONTROL) || keyDown(VK_SHIFT) || keyDown(VK_MENU) || keyDown(VK_LWIN) || keyDown(VK_RWIN))
    return false;
  HWND foreground = GetForegroundWindow();
  if (!isExplorerFileView(foreground))
    return false;
  if (!g_handler || !g_handler(PasteTarget{reinterpret_cast<quintptr>(foreground)}))
    return false;

  g_swallowVUp = true;
  return true;
}

bool runningAsSystem()
{
  static const bool system = [] {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
      return false;
    BYTE buffer[256];
    DWORD size = 0;
    bool result = false;
    if (GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &size)) {
      result = IsWellKnownSid(reinterpret_cast<TOKEN_USER *>(buffer)->User.Sid, WinLocalSystemSid) != FALSE;
    }
    CloseHandle(token);
    return result;
  }();
  return system;
}

//! Token of the user logged on to our session (only when running as SYSTEM).
HANDLE userToken()
{
  DWORD sessionId = 0;
  if (!ProcessIdToSessionId(GetCurrentProcessId(), &sessionId))
    return nullptr;
  HANDLE token = nullptr;
  if (!WTSQueryUserToken(sessionId, &token))
    return nullptr;
  return token;
}

bool openClipboard()
{
  for (int i = 0; i < 10; ++i) {
    if (OpenClipboard(g_window))
      return true;
    Sleep(20);
  }
  return false;
}

} // namespace

QString macAddressOf(const QString &address)
{
  IN_ADDR ip = {};
  if (InetPtonW(AF_INET, address.toStdWString().c_str(), &ip) != 1)
    return {};
  UCHAR mac[8] = {};
  ULONG length = sizeof(mac);
  if (SendARP(ip.S_un.S_addr, 0, mac, &length) != NO_ERROR || length != 6)
    return {};
  return QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(mac), 6).toHex(':').toUpper());
}

int secondsSinceInput()
{
  LASTINPUTINFO info = {sizeof(info), 0};
  if (!GetLastInputInfo(&info))
    return -1;
  return static_cast<int>((GetTickCount() - info.dwTime) / 1000);
}

void declareUserActivity()
{
  // the other computer only says so while someone uses it: keep the display on a moment
  SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
}

bool pasteShortcutWatched()
{
  return true;
}

void init(PasteRequestHandler handler)
{
  g_handler = std::move(handler);
  // clipboard writes need an owner window, and it receives the clipboard change notifications
  static const wchar_t *const className = L"MKFFileShareWindow";
  WNDCLASSW windowClass{};
  windowClass.lpfnWndProc = &windowProc;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpszClassName = className;
  RegisterClassW(&windowClass);
  g_window = CreateWindowExW(
      0, className, L"MKFFileShare", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, windowClass.hInstance, nullptr
  );
  if (g_window == nullptr) {
    LOG_WARN("file share: could not create the clipboard window, error %lu", GetLastError());
  } else {
    g_listening = AddClipboardFormatListener(g_window) != FALSE;
    if (!g_listening)
      LOG_WARN("file share: could not watch the clipboard, error %lu", GetLastError());
  }
  LOG_INFO(
      "file share: watching the clipboard (sequence %lu, notifications %s)", GetClipboardSequenceNumber(),
      g_listening ? "on" : "off"
  );
  hooks::windowsKeyFilter() = &keyFilter;
}

void shutdown()
{
  if (g_powerWindow != nullptr) {
    DestroyWindow(g_powerWindow);
    g_powerWindow = nullptr;
  }
  hooks::windowsKeyFilter() = nullptr;
  if (g_window != nullptr) {
    if (g_listening)
      RemoveClipboardFormatListener(g_window);
    g_listening = false;
    DestroyWindow(g_window);
    g_window = nullptr;
  }
}

quint64 clipboardChangeCount()
{
  // changes when either the sequence number or the notification count changes
  return (static_cast<quint64>(g_clipboardUpdates.load()) << 32) | GetClipboardSequenceNumber();
}

namespace {

//! The bytes of a clipboard handle.
QByteArray globalBytes(HANDLE handle)
{
  QByteArray bytes;
  if (handle == nullptr)
    return bytes;
  const SIZE_T size = GlobalSize(handle);
  if (const void *data = GlobalLock(handle); data != nullptr) {
    bytes = QByteArray(static_cast<const char *>(data), static_cast<qsizetype>(size));
    GlobalUnlock(handle);
  }
  return bytes;
}

//! Password managers mark what they copy so that clipboard history and
//! clipboard monitors leave it alone. Call with the clipboard open.
bool clipboardIsPrivate()
{
  static const UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
  static const UINT history = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
  static const UINT cloud = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
  if (IsClipboardFormatAvailable(exclude))
    return true;
  for (const UINT format : {history, cloud}) {
    if (!IsClipboardFormatAvailable(format))
      continue;
    const QByteArray value = globalBytes(GetClipboardData(format));
    if (value.size() >= static_cast<qsizetype>(sizeof(DWORD)) && *reinterpret_cast<const DWORD *>(value.constData()) == 0)
      return true;
  }
  return false;
}

//! A device independent bitmap from the clipboard as the bytes of a .bmp file.
QByteArray bmpFromDib(const QByteArray &dib)
{
  if (dib.size() < static_cast<qsizetype>(sizeof(BITMAPINFOHEADER)))
    return {};
  const auto *info = reinterpret_cast<const BITMAPINFOHEADER *>(dib.constData());
  DWORD offset = info->biSize;
  if (info->biSize == sizeof(BITMAPINFOHEADER) && info->biCompression == BI_BITFIELDS)
    offset += 3 * sizeof(DWORD); // the color masks follow the header
  DWORD colors = info->biClrUsed;
  if (colors == 0 && info->biBitCount <= 8)
    colors = 1u << info->biBitCount;
  offset += colors * sizeof(RGBQUAD);
  BITMAPFILEHEADER file = {};
  file.bfType = 0x4D42; // "BM"
  file.bfSize = static_cast<DWORD>(sizeof(file) + dib.size());
  file.bfOffBits = static_cast<DWORD>(sizeof(file) + offset);
  return QByteArray(reinterpret_cast<const char *>(&file), sizeof(file)) + dib;
}

//! What is on the clipboard, read in this process: "F\n" and one file per
//! line, "T\n" and UTF-8 text, "I\n" and a PNG or BMP image, or nothing.
QByteArray readClipboardRaw()
{
  if (CountClipboardFormats() == 0)
    return {};
  if (!openClipboard()) {
    LOG_WARN("file share: could not open the clipboard, error %lu", GetLastError());
    return {};
  }
  static const UINT pngFormat = RegisterClipboardFormatW(L"PNG");
  QByteArray raw;
  if (clipboardIsPrivate()) {
    LOG_DEBUG("file share: the clipboard content is marked private");
  } else if (IsClipboardFormatAvailable(CF_HDROP)) {
    raw = "F\n";
    if (auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP)); drop != nullptr) {
      const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
      for (UINT i = 0; i < count; ++i) {
        const UINT length = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring path(length + 1, L'\0');
        DragQueryFileW(drop, i, path.data(), length + 1);
        path.resize(length);
        raw += QDir::toNativeSeparators(QString::fromStdWString(path)).toUtf8() + '\n';
      }
    } else {
      LOG_WARN("file share: could not read the copied files from the clipboard, error %lu", GetLastError());
    }
  } else if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
    const QByteArray text = globalBytes(GetClipboardData(CF_UNICODETEXT));
    const auto *chars = reinterpret_cast<const wchar_t *>(text.constData());
    const qsizetype length = static_cast<qsizetype>(wcsnlen(chars, static_cast<size_t>(text.size()) / sizeof(wchar_t)));
    raw = "T\n" + QString::fromWCharArray(chars, length).toUtf8();
  } else if (IsClipboardFormatAvailable(pngFormat)) {
    raw = "I\n" + globalBytes(GetClipboardData(pngFormat));
  } else if (IsClipboardFormatAvailable(CF_DIB)) {
    raw = "I\n" + bmpFromDib(globalBytes(GetClipboardData(CF_DIB)));
  }
  CloseClipboard();
  return raw;
}

void enablePrivilege(const wchar_t *name)
{
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
    return;
  TOKEN_PRIVILEGES privileges{};
  privileges.PrivilegeCount = 1;
  privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  if (LookupPrivilegeValueW(nullptr, name, &privileges.Privileges[0].Luid))
    AdjustTokenPrivileges(token, FALSE, &privileges, 0, nullptr, nullptr);
  CloseHandle(token);
}

QString quoteArgument(const QString &argument)
{
  QString quoted = argument;
  quoted.replace(QLatin1Char('"'), QStringLiteral("\\\""));
  return QLatin1Char('"') + quoted + QLatin1Char('"');
}

//! Runs a program as the logged on user (the core may run as SYSTEM), waits
//! for it at most \p timeoutMs and collects what it prints when \p output
//! is given. Returns its exit code, or -1 when it could not run in time.
int runAsUserProcess(const QString &program, const QStringList &arguments, int timeoutMs, QByteArray *output)
{
  HANDLE token = nullptr;
  if (runningAsSystem()) {
    token = userToken();
    if (token == nullptr) {
      LOG_DEBUG("file share: no logged on user to run %s", qPrintable(program));
      return -1;
    }
    static const bool privileges = [] {
      enablePrivilege(SE_ASSIGNPRIMARYTOKEN_NAME);
      enablePrivilege(SE_INCREASE_QUOTA_NAME);
      return true;
    }();
    (void)privileges;
  }

  SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
  HANDLE readPipe = nullptr;
  HANDLE writePipe = nullptr;
  if (output != nullptr) {
    if (!CreatePipe(&readPipe, &writePipe, &attributes, 1 << 20)) {
      LOG_WARN("file share: could not create a pipe for %s, error %lu", qPrintable(program), GetLastError());
      if (token != nullptr)
        CloseHandle(token);
      return -1;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
  }

  // the program inherits only the write end of the pipe, not the core's sockets
  SIZE_T listSize = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &listSize);
  std::vector<BYTE> listBuffer(listSize);
  auto *attributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(listBuffer.data());
  const bool haveList = output != nullptr && InitializeProcThreadAttributeList(attributeList, 1, 0, &listSize) &&
                        UpdateProcThreadAttribute(
                            attributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &writePipe, sizeof(writePipe), nullptr,
                            nullptr
                        );

  const std::wstring exe = QDir::toNativeSeparators(program).toStdWString();
  QString commandText = quoteArgument(QDir::toNativeSeparators(program));
  for (const auto &argument : arguments)
    commandText += QLatin1Char(' ') + quoteArgument(argument);
  std::wstring commandLine = commandText.toStdWString();
  wchar_t desktop[] = L"winsta0\\default";

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.lpDesktop = desktop;
  if (output != nullptr) {
    // a helper that only prints: no window
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.StartupInfo.hStdOutput = writePipe;
    startup.StartupInfo.hStdError = writePipe;
  }
  startup.lpAttributeList = haveList ? attributeList : nullptr;

  void *environment = nullptr;
  if (token != nullptr)
    CreateEnvironmentBlock(&environment, token, FALSE);
  PROCESS_INFORMATION process{};
  const DWORD flags = (output != nullptr ? CREATE_NO_WINDOW : 0) | CREATE_UNICODE_ENVIRONMENT |
                      (haveList ? EXTENDED_STARTUPINFO_PRESENT : 0);
  const BOOL started = token != nullptr
                           ? CreateProcessAsUserW(
                                 token, exe.c_str(), commandLine.data(), nullptr, nullptr, haveList, flags, environment,
                                 nullptr, &startup.StartupInfo, &process
                             )
                           : CreateProcessW(
                                 exe.c_str(), commandLine.data(), nullptr, nullptr, haveList, flags, nullptr, nullptr,
                                 &startup.StartupInfo, &process
                             );
  const DWORD startError = GetLastError();
  if (environment != nullptr)
    DestroyEnvironmentBlock(environment);
  if (haveList)
    DeleteProcThreadAttributeList(attributeList);
  if (writePipe != nullptr)
    CloseHandle(writePipe);
  if (token != nullptr)
    CloseHandle(token);
  if (!started) {
    LOG_WARN("file share: could not start %s, error %lu", qPrintable(program), startError);
    if (readPipe != nullptr)
      CloseHandle(readPipe);
    return -1;
  }

  // read everything it prints until it exits, for at most timeoutMs
  const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(timeoutMs);
  bool exited = false;
  bool timedOut = false;
  while (true) {
    if (readPipe != nullptr) {
      DWORD available = 0;
      if (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr) && available > 0) {
        std::vector<char> buffer(available);
        DWORD read = 0;
        if (ReadFile(readPipe, buffer.data(), available, &read, nullptr)) {
          output->append(buffer.data(), static_cast<int>(read));
          continue;
        }
      }
    }
    if (exited)
      break;
    if (GetTickCount64() > deadline) {
      LOG_WARN("file share: %s did not finish in time", qPrintable(program));
      TerminateProcess(process.hProcess, 1);
      timedOut = true;
      break;
    }
    exited = WaitForSingleObject(process.hProcess, 20) == WAIT_OBJECT_0;
  }
  DWORD exitCode = 0;
  GetExitCodeProcess(process.hProcess, &exitCode);
  if (readPipe != nullptr)
    CloseHandle(readPipe);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return timedOut ? -1 : static_cast<int>(exitCode);
}

//! The elevated core (SYSTEM) does not see what Explorer and other apps put
//! on the clipboard, so it runs itself as the logged on user in helper mode
//! (printClipboard) and reads its output.
QByteArray readClipboardRawAsUser()
{
  wchar_t exe[MAX_PATH] = {0};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  QByteArray output;
  if (runAsUserProcess(QString::fromWCharArray(exe), {QString::fromLatin1(kClipboardHelperArg)}, 8000, &output) < 0)
    return {};
  return output;
}

} // namespace

ClipboardContent clipboardContent()
{
  constexpr qsizetype kMaxText = 1024 * 1024;
  const QByteArray raw = runningAsSystem() ? readClipboardRawAsUser() : readClipboardRaw();
  ClipboardContent content;
  if (raw.size() < 2 || raw.at(1) != '\n')
    return content;
  const QByteArray payload = raw.mid(2);
  switch (raw.at(0)) {
  case 'F':
    for (const auto &line : QString::fromUtf8(payload).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
      if (const QString path = line.trimmed(); !path.isEmpty())
        content.files.append(QDir::fromNativeSeparators(path));
    }
    break;
  case 'T':
    content.text = QString::fromUtf8(payload).left(kMaxText);
    break;
  case 'I':
    if (payload.startsWith("\x89PNG")) {
      content.png = payload;
    } else if (QImage image; image.loadFromData(payload)) {
      QBuffer buffer(&content.png);
      buffer.open(QIODevice::WriteOnly);
      image.save(&buffer, "PNG");
    }
    break;
  default:
    break;
  }
  LOG_DEBUG(
      "file share: clipboard has %d file(s), %d characters, %d bytes of image", static_cast<int>(content.files.size()),
      static_cast<int>(content.text.size()), static_cast<int>(content.png.size())
  );
  return content;
}

int runUserProgram(const QString &program, const QStringList &arguments, int timeoutMs)
{
  return runAsUserProcess(program, arguments, timeoutMs, nullptr);
}

int printClipboard()
{
  const QByteArray output = readClipboardRaw();
  const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  qsizetype done = 0;
  while (done < output.size()) {
    DWORD written = 0;
    const DWORD chunk = static_cast<DWORD>(std::min<qsizetype>(output.size() - done, 1 << 20));
    if (!WriteFile(out, output.constData() + done, chunk, &written, nullptr) || written == 0)
      return 1;
    done += written;
  }
  return 0;
}

quint64 writeClipboardFiles(const QStringList &paths)
{
  // DROPFILES followed by a double null terminated list of wide strings
  std::vector<wchar_t> list;
  for (const auto &path : paths) {
    const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
    list.insert(list.end(), native.begin(), native.end());
    list.push_back(L'\0');
  }
  list.push_back(L'\0');

  const SIZE_T size = sizeof(DROPFILES) + list.size() * sizeof(wchar_t);
  HGLOBAL dropData = GlobalAlloc(GHND, size);
  HGLOBAL effectData = GlobalAlloc(GHND, sizeof(DWORD));
  if (dropData == nullptr || effectData == nullptr)
    return GetClipboardSequenceNumber();

  auto *drop = static_cast<DROPFILES *>(GlobalLock(dropData));
  drop->pFiles = sizeof(DROPFILES);
  drop->fWide = TRUE;
  memcpy(reinterpret_cast<BYTE *>(drop) + sizeof(DROPFILES), list.data(), list.size() * sizeof(wchar_t));
  GlobalUnlock(dropData);

  // "cut": Explorer moves the files out of the staging folder (instant on the same drive)
  *static_cast<DWORD *>(GlobalLock(effectData)) = DROPEFFECT_MOVE;
  GlobalUnlock(effectData);

  static const UINT preferredDropEffect = RegisterClipboardFormatW(L"Preferred DropEffect");
  if (!openClipboard()) {
    LOG_WARN("file share: could not open the clipboard");
    GlobalFree(dropData);
    GlobalFree(effectData);
    return GetClipboardSequenceNumber();
  }
  EmptyClipboard();
  if (SetClipboardData(CF_HDROP, dropData) == nullptr)
    GlobalFree(dropData);
  if (SetClipboardData(preferredDropEffect, effectData) == nullptr)
    GlobalFree(effectData);
  CloseClipboard();
  return GetClipboardSequenceNumber();
}

void sendPaste(const PasteTarget &target)
{
  HWND window = reinterpret_cast<HWND>(target.window);
  if (IsWindow(window) && GetForegroundWindow() != window) {
    const DWORD foregroundThread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const DWORD thisThread = GetCurrentThreadId();
    AttachThreadInput(thisThread, foregroundThread, TRUE);
    SetForegroundWindow(window);
    AttachThreadInput(thisThread, foregroundThread, FALSE);
  }

  std::vector<INPUT> inputs;
  auto add = [&inputs](WORD vk, bool up) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = vk;
    input.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    input.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    input.ki.dwExtraInfo = hooks::kInjectedMarker;
    inputs.push_back(input);
  };
  const bool controlHeld = keyDown(VK_CONTROL);
  if (!controlHeld)
    add(VK_CONTROL, false);
  add('V', false);
  add('V', true);
  if (!controlHeld)
    add(VK_CONTROL, true);
  SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
}

QString stagingRoot()
{
  static QMutex mutex;
  static QString cached;
  QMutexLocker locker(&mutex);
  if (!cached.isEmpty())
    return cached;

  QString localAppData;
  if (runningAsSystem()) {
    // the core runs elevated as SYSTEM: use the logged on user's profile
    if (HANDLE token = userToken(); token != nullptr) {
      wchar_t profile[MAX_PATH] = {0};
      DWORD size = MAX_PATH;
      if (GetUserProfileDirectoryW(token, profile, &size))
        localAppData = QString::fromWCharArray(profile) + QStringLiteral("/AppData/Local");
      CloseHandle(token);
    }
  } else {
    PWSTR path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path)))
      localAppData = QString::fromWCharArray(path);
    CoTaskMemFree(path);
  }
  if (localAppData.isEmpty())
    return QDir::tempPath() + QStringLiteral("/MKF/incoming");

  cached = QDir::cleanPath(QDir::fromNativeSeparators(localAppData) + QStringLiteral("/MKF/incoming"));
  return cached;
}

QString pasteShortcutText()
{
  return QStringLiteral("Ctrl+V");
}

namespace {

//! A known folder of the logged in user (the core may run as SYSTEM).
QString userKnownFolder(REFKNOWNFOLDERID id)
{
  HANDLE token = runningAsSystem() ? userToken() : nullptr;
  PWSTR path = nullptr;
  QString result;
  if (SUCCEEDED(SHGetKnownFolderPath(id, 0, token, &path)))
    result = QDir::fromNativeSeparators(QString::fromWCharArray(path));
  CoTaskMemFree(path);
  if (token != nullptr)
    CloseHandle(token);
  return result;
}

} // namespace

QString downloadsDir()
{
  return userKnownFolder(FOLDERID_Downloads);
}

quint64 writeClipboardText(const QString &text)
{
  const std::wstring wide = text.toStdWString();
  const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
  HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (data == nullptr)
    return GetClipboardSequenceNumber();
  std::memcpy(GlobalLock(data), wide.c_str(), bytes);
  GlobalUnlock(data);
  if (!openClipboard()) {
    LOG_WARN("file share: could not open the clipboard");
    GlobalFree(data);
    return GetClipboardSequenceNumber();
  }
  EmptyClipboard();
  if (SetClipboardData(CF_UNICODETEXT, data) == nullptr)
    GlobalFree(data);
  CloseClipboard();
  return GetClipboardSequenceNumber();
}

QString osName()
{
  return QStringLiteral("windows");
}

void watchPower(std::function<void(const QString &state)> callback)
{
  g_powerCallback = std::move(callback);
  if (g_powerWindow == nullptr) {
    // a hidden top level window of the class registered in init()
    g_powerWindow = CreateWindowExW(
        WS_EX_TOOLWINDOW, L"MKFFileShareWindow", L"MKFPower", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
        GetModuleHandleW(nullptr), nullptr
    );
  }
}

QStringList powerActions()
{
  QStringList actions;
  if (IsPwrSuspendAllowed())
    actions << QStringLiteral("sleep");
  if (IsPwrHibernateAllowed())
    actions << QStringLiteral("hibernate");
  return actions;
}

bool requestPower(const QString &action)
{
  if (!powerActions().contains(action))
    return false;
  const bool hibernate = action == QStringLiteral("hibernate");
  if (qEnvironmentVariableIsSet("MKF_POWER_DRY_RUN")) {
    LOG_INFO("file share: would %s now (dry run)", hibernate ? "hibernate" : "sleep");
    return true;
  }
  // a moment later, so that the phone gets the answer; SetSuspendState returns after waking up
  std::thread([hibernate] {
    Sleep(1500);
    enablePrivilege(SE_SHUTDOWN_NAME);
    if (!SetSuspendState(hibernate ? TRUE : FALSE, FALSE, FALSE))
      LOG_WARN("file share: could not %s, error %lu", hibernate ? "hibernate" : "sleep", GetLastError());
  }).detach();
  return true;
}

bool systemShuttingDown()
{
  return GetSystemMetrics(SM_SHUTTINGDOWN) != 0;
}

void setLidAwake(bool)
{
}

void removeSendTo()
{
  const QString sendTo = userKnownFolder(FOLDERID_SendTo);
  if (!sendTo.isEmpty())
    runAsUser([&] { QFile::remove(sendTo + QStringLiteral("/Celular (MKF).lnk")); });
}

void installSendTo(const QString &guiExe)
{
  const QString sendTo = userKnownFolder(FOLDERID_SendTo);
  if (sendTo.isEmpty() || !QFileInfo::exists(guiExe))
    return;
  const QString linkPath = QDir::toNativeSeparators(sendTo + QStringLiteral("/Celular (MKF).lnk"));

  runAsUser([&] {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IShellLinkW *link = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
      const std::wstring exe = QDir::toNativeSeparators(guiExe).toStdWString();
      link->SetPath(exe.c_str());
      link->SetArguments(L"--send-to-phone");
      link->SetDescription(L"Enviar para o celular com o MKF");
      link->SetIconLocation(exe.c_str(), 0);
      IPersistFile *file = nullptr;
      if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
        if (FAILED(file->Save(linkPath.toStdWString().c_str(), TRUE)))
          LOG_WARN("file share: could not create the Send To shortcut");
        file->Release();
      }
      link->Release();
    }
    if (SUCCEEDED(init))
      CoUninitialize();
  });
}

void runAsUser(const std::function<void()> &work)
{
  HANDLE token = runningAsSystem() ? userToken() : nullptr;
  const bool impersonating = token != nullptr && ImpersonateLoggedOnUser(token);
  work();
  if (impersonating)
    RevertToSelf();
  if (token != nullptr)
    CloseHandle(token);
}

} // namespace deskflow::fileshare::platform
