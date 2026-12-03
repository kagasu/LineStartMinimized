#include <windows.h>
#include <tlhelp32.h>

#include <iterator>
#include <string>
#include <string_view>
#include <vector>

// ---- 設定 ---------------------------------------------------------------

// 起動直後にメイン ウィンドウが現れるのを待つ最大時間
constexpr ULONGLONG kLaunchTimeoutMs = 60ULL * 1000;
// 既に起動済みでウィンドウが出ていない (= タスクトレイ常駐中) ときに様子を見る時間
constexpr ULONGLONG kExistingGraceMs = 2ULL * 1000;
// 閉じた後に再表示されないかを監視する最大時間
constexpr ULONGLONG kWatchTimeoutMs = 180ULL * 1000;
// 最後に閉じてからこの時間ウィンドウが出なければ終了
constexpr ULONGLONG kQuietMs = 5ULL * 1000;
// 監視間隔
constexpr DWORD kPollMs = 200;

// 監視対象のプロセス名 (LINE 本体)
constexpr wchar_t kLineProcessName[] = L"LINE.exe";
// 起動用ランチャーのプロセス名
constexpr wchar_t kLauncherProcessName[] = L"LineLauncher.exe";

struct Candidate {
  const wchar_t* relativePath;  // %LOCALAPPDATA% からの相対パス
};

// 上から順に，存在するものを使用する
constexpr Candidate kCandidates[] = {
    {L"\\LINE\\bin\\LineLauncher.exe"},
    {L"\\LINE\\bin\\Line.exe"},
};

// ---- 補助関数 -----------------------------------------------------------

static bool EqualsIgnoreCase(const std::wstring& a, const std::wstring& b) {
  return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(),
                              static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

static std::wstring FileNamePart(std::wstring_view path) {
  const size_t separator = path.find_last_of(L"\\/");
  return std::wstring(separator == std::wstring_view::npos ? path : path.substr(separator + 1));
}

static std::wstring LocalAppDataDirectory() {
  wchar_t buffer[MAX_PATH] = {};
  const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
  return (length > 0 && length < MAX_PATH) ? std::wstring(buffer, length) : std::wstring();
}

static bool FileExists(const std::wstring& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static bool IsRunning(const wchar_t* exeName) {
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return false;

  PROCESSENTRY32W entry = {sizeof(PROCESSENTRY32W)};
  bool found = false;
  if (Process32FirstW(snapshot, &entry)) {
    do {
      if (_wcsicmp(entry.szExeFile, exeName) == 0) {
        found = true;
        break;
      }
    } while (Process32NextW(snapshot, &entry));
  }
  CloseHandle(snapshot);
  return found;
}

// LINE を起動する．起動できたら true．
static bool LaunchLine() {
  const std::wstring localAppData = LocalAppDataDirectory();
  if (localAppData.empty()) return false;

  for (const Candidate& candidate : kCandidates) {
    const std::wstring exePath = localAppData + candidate.relativePath;
    if (!FileExists(exePath)) continue;

    std::wstring commandLine = L"\"" + exePath + L"\"";

    STARTUPINFOW startupInfo = {sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION processInfo = {};
    const BOOL created = CreateProcessW(exePath.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                                        0, nullptr, nullptr, &startupInfo, &processInfo);
    if (created) {
      CloseHandle(processInfo.hThread);
      CloseHandle(processInfo.hProcess);
    }
    return created != FALSE;
  }
  return false;
}

// 起動時のスプラッシュ (ロゴ) ウィンドウかどうかを判定する．
//   LINE.exe のスプラッシュ : クラス Qt6xxQWindowIcon / タイトル "LINE" / 枠なし (WS_CAPTION 無し)
//   LineLauncher.exe のもの : クラス "SPLASH" / タイトル "Banner"
//   メイン ウィンドウは同じクラス・タイトルだが WS_CAPTION を持つので区別できる
static bool IsSplashWindow(HWND window) {
  wchar_t className[64] = {};
  if (GetClassNameW(window, className, static_cast<int>(std::size(className))) <= 0) return false;

  if (_wcsicmp(className, L"SPLASH") == 0) return true;
  if (wcsstr(className, L"QWindowIcon") == nullptr) return false;

  const LONG style = GetWindowLongW(window, GWL_STYLE);
  return (style & WS_CAPTION) != WS_CAPTION;
}

static bool IsSplashHidden(HWND window);

// スプラッシュ ウィンドウを透明 (Opacity 0%) にして見えなくする．
// 既に非表示なら何もしない．
static void HideSplashWindow(HWND window) {
  if (!IsWindowVisible(window)) return;
  if (IsSplashHidden(window)) return;  // 既に透明なら何もしない

  // 別プロセスのウィンドウだが，表示状態の変更だけなら権限は不要
  SetWindowLongW(window, GWL_EXSTYLE, GetWindowLongW(window, GWL_EXSTYLE) | WS_EX_LAYERED);
  SetLayeredWindowAttributes(window, 0, 0, LWA_ALPHA);
}

// 既に透明化済みかどうか (毎回 SetLayeredWindowAttributes を呼ばないための判定)
static bool IsSplashHidden(HWND window) {
  if ((GetWindowLongW(window, GWL_EXSTYLE) & WS_EX_LAYERED) == 0) return false;

  COLORREF key = 0;
  BYTE alpha = 0;
  DWORD flags = 0;
  if (!GetLayeredWindowAttributes(window, &key, &alpha, &flags)) return false;
  return (flags & LWA_ALPHA) != 0 && alpha == 0;
}

// ウィンドウが LINE 関連のプロセス (LINE.exe / LineLauncher.exe) のものかを調べる．
static bool IsLineProcessWindow(HWND window) {
  DWORD processId = 0;
  GetWindowThreadProcessId(window, &processId);
  if (processId == 0) return false;
  if (processId == GetCurrentProcessId()) return false;  // 自分自身は対象外

  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
  if (process == nullptr) return false;

  wchar_t imagePath[MAX_PATH * 4] = {};
  DWORD size = static_cast<DWORD>(std::size(imagePath));
  const bool queried = QueryFullProcessImageNameW(process, 0, imagePath, &size) != 0;
  CloseHandle(process);
  if (!queried) return false;

  const std::wstring name = FileNamePart(std::wstring_view(imagePath, size));
  return EqualsIgnoreCase(name, kLineProcessName) || EqualsIgnoreCase(name, kLauncherProcessName);
}

// 表示中のトップレベル ウィンドウ (オーナー無し) が LINE 本体のものかを調べる．
static BOOL CALLBACK EnumLineWindows(HWND window, LPARAM lParam) {
  auto* found = reinterpret_cast<std::vector<HWND>*>(lParam);

  if (!IsWindowVisible(window)) return TRUE;
  if (GetWindow(window, GW_OWNER) != nullptr) return TRUE;  // ポップアップ / ツール ウィンドウは除外

  // コンソール ホストのウィンドウはアタッチ先のプロセス ID を返すことがあるため除外する
  wchar_t className[64] = {};
  if (GetClassNameW(window, className, static_cast<int>(std::size(className))) > 0) {
    if (_wcsicmp(className, L"ConsoleWindowClass") == 0 ||
        _wcsicmp(className, L"PseudoConsoleWindow") == 0 ||
        _wcsicmp(className, L"CASCADIA_HOSTING_WINDOW_CLASS") == 0) {
      return TRUE;
    }
  }

  if (!IsLineProcessWindow(window)) return TRUE;

  // スプラッシュ (起動中のロゴ) は閉じずに透明化する
  if (IsSplashWindow(window)) {
    HideSplashWindow(window);
    return TRUE;
  }

  // メイン ウィンドウの判定には LINE.exe のものだけを使う
  DWORD processId = 0;
  GetWindowThreadProcessId(window, &processId);
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
  if (process != nullptr) {
    wchar_t imagePath[MAX_PATH * 4] = {};
    DWORD size = static_cast<DWORD>(std::size(imagePath));
    const bool isLine =
        QueryFullProcessImageNameW(process, 0, imagePath, &size) != 0 &&
        EqualsIgnoreCase(FileNamePart(std::wstring_view(imagePath, size)), kLineProcessName);
    CloseHandle(process);
    if (isLine) found->push_back(window);
  }
  return TRUE;
}

static std::vector<HWND> FindLineWindows() {
  std::vector<HWND> windows;
  EnumWindows(EnumLineWindows, reinterpret_cast<LPARAM>(&windows));
  return windows;
}

static void CloseWindows(const std::vector<HWND>& windows) {
  for (HWND window : windows) PostMessageW(window, WM_CLOSE, 0, 0);
}

// スプラッシュは一瞬で消えることがあるので，ポーリングでは取り逃す．
// EVENT_OBJECT_SHOW をフックしてウィンドウが表示された瞬間に透明化する．
static void CALLBACK OnShowEvent(HWINEVENTHOOK, DWORD event, HWND window, LONG idObject,
                                 LONG idChild, DWORD, DWORD) {
  if (event != EVENT_OBJECT_SHOW) return;
  if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
  if (window == nullptr) return;
  if (GetWindow(window, GW_OWNER) != nullptr) return;  // ポップアップ / ツール ウィンドウは除外
  if (!IsLineProcessWindow(window)) return;
  if (!IsSplashWindow(window)) return;

  HideSplashWindow(window);
}

// ---- エントリ ポイント --------------------------------------------------

int main() {
  // 二重起動防止 (複数のインスタンスが同じウィンドウを閉じてしまうのを避ける)
  HANDLE instance = CreateMutexW(nullptr, TRUE, L"Local\\LineStartMinimized.Launcher");
  if (instance != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) return 0;

  // ウィンドウの表示を捉えるフック (メッセージ ループで配送される)
  HWINEVENTHOOK showHook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr,
                                           OnShowEvent, 0, 0,
                                           WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

  // LINE が起動していなければ起動する
  const bool alreadyRunning = IsRunning(kLineProcessName) || IsRunning(kLauncherProcessName);
  const bool launched = alreadyRunning ? false : LaunchLine();

  // 起動直後に一度だけ表示されるメイン ウィンドウを待って閉じる．
  // 起動済みでウィンドウが無ければ，タスクトレイ常駐中なので短時間で諦める．
  const ULONGLONG launchDeadline =
      GetTickCount64() + (launched ? kLaunchTimeoutMs : kExistingGraceMs);

  std::vector<HWND> windows;
  ULONGLONG lastClosed = 0;
  bool closedSomething = false;

  // フックのコールバックを配送しながら待つ (Sleep では配送されない)
  auto pump = [](DWORD milliseconds) {
    const ULONGLONG until = GetTickCount64() + milliseconds;
    MSG message;
    for (;;) {
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
      const ULONGLONG now = GetTickCount64();
      if (now >= until) break;
      MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(until - now), QS_ALLINPUT,
                                  MWMO_INPUTAVAILABLE);
    }
  };

  for (;;) {
    windows = FindLineWindows();
    if (!windows.empty()) {
      CloseWindows(windows);
      lastClosed = GetTickCount64();
      closedSomething = true;
      break;
    }
    if (GetTickCount64() >= launchDeadline) break;
    pump(kPollMs);
  }

  // 再表示対策．ただし落ち着いたら早期終了する
  if (closedSomething) {
    const ULONGLONG watchDeadline = GetTickCount64() + kWatchTimeoutMs;
    while (GetTickCount64() < watchDeadline) {
      windows = FindLineWindows();
      if (!windows.empty()) {
        CloseWindows(windows);
        lastClosed = GetTickCount64();
      } else if (GetTickCount64() - lastClosed >= kQuietMs) {
        break;
      }
      pump(kPollMs);
    }
  }

  if (showHook != nullptr) UnhookWinEvent(showHook);
  if (instance != nullptr) CloseHandle(instance);
  return 0;
}
