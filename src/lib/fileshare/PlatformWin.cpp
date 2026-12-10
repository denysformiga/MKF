/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/Platform.h"

#include "base/Log.h"
#include "common/FileShareHooks.h"

#include <QDir>
#include <QMutex>

#include <atomic>
#include <cwchar>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <shellapi.h>
#include <shlobj.h>
#include <userenv.h>
#include <wtsapi32.h>

namespace deskflow::fileshare::platform {

namespace {

PasteRequestHandler g_handler;
std::atomic<bool> g_swallowVUp{false};
HWND g_window = nullptr;
std::atomic<quint32> g_clipboardUpdates{0};
bool g_listening = false;

//! Window procedure of our message-only window: counts clipboard changes.
//! The clipboard sequence number alone is not reliable for the elevated core
//! started by the daemon, Deskflow itself relies on these notifications.
LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
  if (message == WM_CLIPBOARDUPDATE) {
    ++g_clipboardUpdates;
    return 0;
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

void init(PasteRequestHandler handler)
{
  g_handler = std::move(handler);
  // clipboard writes need an owner window, and it receives the clipboard change notifications
  static const wchar_t *const className = L"DeskflowFileShareWindow";
  WNDCLASSW windowClass{};
  windowClass.lpfnWndProc = &windowProc;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpszClassName = className;
  RegisterClassW(&windowClass);
  g_window = CreateWindowExW(
      0, className, L"DeskflowFileShare", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, windowClass.hInstance, nullptr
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

//! Reads the files on the clipboard in this process.
QStringList readClipboardFiles()
{
  QStringList files;
  if (!IsClipboardFormatAvailable(CF_HDROP))
    return files;
  if (!openClipboard()) {
    LOG_WARN("file share: could not open the clipboard to read the copied files, error %lu", GetLastError());
    return files;
  }
  auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
  if (drop == nullptr)
    LOG_WARN("file share: could not read the copied files from the clipboard, error %lu", GetLastError());
  if (drop != nullptr) {
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
      const UINT length = DragQueryFileW(drop, i, nullptr, 0);
      std::wstring path(length + 1, L'\0');
      DragQueryFileW(drop, i, path.data(), length + 1);
      path.resize(length);
      files.append(QDir::fromNativeSeparators(QString::fromStdWString(path)));
    }
  }
  CloseClipboard();
  return files;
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

//! The elevated core (SYSTEM) does not see the files Explorer puts on the
//! clipboard, so it runs itself as the logged on user in helper mode
//! (printClipboardFiles) and reads the list from its output.
QStringList readClipboardFilesAsUser()
{
  QStringList files;
  HANDLE token = userToken();
  if (token == nullptr) {
    LOG_DEBUG("file share: no logged on user to read the clipboard");
    return files;
  }

  static const bool privileges = [] {
    enablePrivilege(SE_ASSIGNPRIMARYTOKEN_NAME);
    enablePrivilege(SE_INCREASE_QUOTA_NAME);
    return true;
  }();
  (void)privileges;

  SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
  HANDLE readPipe = nullptr;
  HANDLE writePipe = nullptr;
  if (!CreatePipe(&readPipe, &writePipe, &attributes, 1 << 20)) {
    LOG_WARN("file share: could not create a pipe for the clipboard helper, error %lu", GetLastError());
    CloseHandle(token);
    return files;
  }
  SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

  // the helper inherits only the write end of the pipe, not the core's sockets
  SIZE_T listSize = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &listSize);
  std::vector<BYTE> listBuffer(listSize);
  auto *attributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(listBuffer.data());
  const bool haveList = InitializeProcThreadAttributeList(attributeList, 1, 0, &listSize) &&
                        UpdateProcThreadAttribute(
                            attributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &writePipe, sizeof(writePipe), nullptr,
                            nullptr
                        );

  wchar_t exe[MAX_PATH] = {0};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::wstring commandLine = L"\"" + std::wstring(exe) + L"\" " + QString::fromLatin1(kClipboardHelperArg).toStdWString();
  wchar_t desktop[] = L"winsta0\\default";

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  startup.StartupInfo.wShowWindow = SW_HIDE;
  startup.StartupInfo.hStdOutput = writePipe;
  startup.StartupInfo.hStdError = writePipe;
  startup.StartupInfo.lpDesktop = desktop;
  startup.lpAttributeList = haveList ? attributeList : nullptr;

  void *environment = nullptr;
  CreateEnvironmentBlock(&environment, token, FALSE);
  PROCESS_INFORMATION process{};
  const BOOL started = CreateProcessAsUserW(
      token, exe, commandLine.data(), nullptr, nullptr, TRUE,
      CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | (haveList ? EXTENDED_STARTUPINFO_PRESENT : 0), environment,
      nullptr, &startup.StartupInfo, &process
  );
  const DWORD startError = GetLastError();
  if (environment != nullptr)
    DestroyEnvironmentBlock(environment);
  if (haveList)
    DeleteProcThreadAttributeList(attributeList);
  CloseHandle(writePipe);
  CloseHandle(token);
  if (!started) {
    LOG_WARN("file share: could not start the clipboard helper, error %lu", startError);
    CloseHandle(readPipe);
    return files;
  }

  // read everything the helper prints, for at most 5 seconds
  QByteArray output;
  const ULONGLONG deadline = GetTickCount64() + 5000;
  bool exited = false;
  while (true) {
    DWORD available = 0;
    if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr))
      break; // the helper exited and the pipe is drained
    if (available > 0) {
      std::vector<char> buffer(available);
      DWORD read = 0;
      if (!ReadFile(readPipe, buffer.data(), available, &read, nullptr))
        break;
      output.append(buffer.data(), static_cast<int>(read));
      continue;
    }
    if (exited)
      break;
    if (GetTickCount64() > deadline) {
      LOG_WARN("file share: the clipboard helper did not answer");
      TerminateProcess(process.hProcess, 1);
      break;
    }
    exited = WaitForSingleObject(process.hProcess, 20) == WAIT_OBJECT_0;
  }
  CloseHandle(readPipe);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);

  for (const auto &line : QString::fromUtf8(output).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
    if (const QString path = line.trimmed(); !path.isEmpty())
      files.append(QDir::fromNativeSeparators(path));
  }
  LOG_DEBUG("file share: clipboard helper found %d file(s)", static_cast<int>(files.size()));
  return files;
}

} // namespace

QStringList clipboardFiles()
{
  return runningAsSystem() ? readClipboardFilesAsUser() : readClipboardFiles();
}

int printClipboardFiles()
{
  QByteArray output;
  for (const auto &file : readClipboardFiles())
    output += QDir::toNativeSeparators(file).toUtf8() + '\n';
  DWORD written = 0;
  WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), output.constData(), static_cast<DWORD>(output.size()), &written, nullptr);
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
    return QDir::tempPath() + QStringLiteral("/Deskflow/incoming");

  cached = QDir::cleanPath(QDir::fromNativeSeparators(localAppData) + QStringLiteral("/Deskflow/incoming"));
  return cached;
}

QString pasteShortcutText()
{
  return QStringLiteral("Ctrl+V");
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
