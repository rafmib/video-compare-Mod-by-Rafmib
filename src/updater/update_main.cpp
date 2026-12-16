// video-compare-update.exe: the APPLY step of the built-in updater, a small GUI-subsystem program (no SDL, no FFmpeg, no console).
//
// video-compare.exe starts it when the user clicks Install in the About tab, with the addresses, sizes and SHA-256 sums of the packages to
// download and the arguments to restart with (src/update_helper_args.h), and quits. The helper shows a small window with a progress bar,
// downloads and checks the packages, unpacks them into <folder>\update-staging, renames the files being replaced to "<name>.old", moves
// the new files in and starts video-compare.exe again with the same arguments. When something fails before the replacement starts the
// installation is untouched; when the replacement itself fails the renamed files are put back. Either way the old or the new
// video-compare.exe is started again, and a message box says what went wrong. The details are in update_apply.h.
//
// Test hook (for the scratch tests, not for users): when the environment variable VIDEO_COMPARE_UPDATE_RESULT_FILE names a file, no window
// and no message box is shown; the helper writes the outcome there ("ok" or "failed: <reason>", then "restart: ok" or the error of the
// restart) and exits. Together with VIDEO_COMPARE_UPDATE_URL (a loopback server standing in for GitHub) this lets a test run a whole update
// without a desktop.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include "../utf8_win.h"
#include <commctrl.h>
#include <shellapi.h>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "update_apply.h"

namespace {

constexpr UINT WM_APP_PROGRESS = WM_APP + 1;
constexpr UINT WM_APP_DONE = WM_APP + 2;

struct Shared {
  std::mutex mutex;
  std::string text;
  int percent{0};
  UpdateHelperRequest request;
  UpdateApplyResult result;
  std::string restart_error;
};

Shared g_shared;
HWND g_label = nullptr;
HWND g_bar = nullptr;
bool g_done = false;

std::wstring environment_variable(const wchar_t* name) {
  const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
  if (size == 0) {
    return std::wstring();
  }
  std::wstring value(size, L'\0');
  const DWORD length = GetEnvironmentVariableW(name, &value[0], size);
  value.resize(length);
  return value;
}

void write_result_file(const std::wstring& path, const std::string& text) {
  FILE* file = _wfopen(path.c_str(), L"wb");
  if (file != nullptr) {
    std::fwrite(text.data(), 1, text.size(), file);
    std::fclose(file);
  }
}

std::string result_text(const UpdateApplyResult& result, const std::string& restart_error) {
  return (result.ok ? std::string("ok") : "failed: " + result.error) + "\nrestart: " + (restart_error.empty() ? std::string("ok") : restart_error) + "\n";
}

UpdateApplyHooks make_hooks(HWND window) {
  UpdateApplyHooks hooks;
  hooks.progress = [window](const std::string& text, int percent) {
    {
      std::lock_guard<std::mutex> lock(g_shared.mutex);
      g_shared.text = text;
      g_shared.percent = percent;
    }
    if (window != nullptr) {
      PostMessageW(window, WM_APP_PROGRESS, 0, 0);
    }
  };
  return hooks;
}

void worker(HWND window) {
  const UpdateApplyResult result = apply_update(g_shared.request, make_hooks(window));
  // The old program is started again when the update failed, the new one when it worked: video-compare.exe is in place either way.
  const std::string restart_error = restart_program(g_shared.request.folder, g_shared.request.restart_arguments);
  {
    std::lock_guard<std::mutex> lock(g_shared.mutex);
    g_shared.result = result;
    g_shared.restart_error = restart_error;
  }
  PostMessageW(window, WM_APP_DONE, 0, 0);
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_APP_PROGRESS: {
      std::string text;
      int percent = 0;
      {
        std::lock_guard<std::mutex> lock(g_shared.mutex);
        text = g_shared.text;
        percent = g_shared.percent;
      }
      SetWindowTextW(g_label, utf8_to_wide(text + "...").c_str());
      SendMessageW(g_bar, PBM_SETPOS, static_cast<WPARAM>(percent < 0 ? 0 : percent), 0);
      return 0;
    }
    case WM_APP_DONE: {
      g_done = true;
      UpdateApplyResult result;
      std::string restart_error;
      {
        std::lock_guard<std::mutex> lock(g_shared.mutex);
        result = g_shared.result;
        restart_error = g_shared.restart_error;
      }
      if (!result.ok) {
        MessageBoxW(window, utf8_to_wide("video-compare was not updated.\n\n" + result.error).c_str(), L"video-compare update", MB_OK | MB_ICONERROR);
      } else if (!restart_error.empty()) {
        MessageBoxW(window, utf8_to_wide("video-compare was updated to " + g_shared.request.version + ", but it could not be started again:\n\n" + restart_error).c_str(), L"video-compare update", MB_OK | MB_ICONWARNING);
      }
      DestroyWindow(window);
      return 0;
    }
    case WM_CLOSE:
      if (!g_done) {
        return 0;  // do not abandon the update half way
      }
      break;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  std::vector<std::string> args;
  int count = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &count);
  if (argv != nullptr) {
    for (int i = 1; i < count; ++i) {
      args.push_back(wide_to_utf8(argv[i]));
    }
    LocalFree(argv);
  }
  const std::wstring result_file = environment_variable(L"VIDEO_COMPARE_UPDATE_RESULT_FILE");

  std::string error;
  if (!parse_update_helper_arguments(args, &g_shared.request, &error)) {
    if (!result_file.empty()) {
      write_result_file(result_file, "failed: " + error + "\n");
    } else {
      MessageBoxW(nullptr, utf8_to_wide("video-compare-update.exe is started by video-compare.exe when you click Install in the About tab; it is not meant to be run by hand.\n\n" + error).c_str(), L"video-compare update", MB_OK | MB_ICONINFORMATION);
    }
    return 2;
  }

  if (!result_file.empty()) {
    // No window, no message box: for tests.
    const UpdateApplyResult result = apply_update(g_shared.request, make_hooks(nullptr));
    const std::string restart_error = restart_program(g_shared.request.folder, g_shared.request.restart_arguments);
    write_result_file(result_file, result_text(result, restart_error));
    return result.ok ? 0 : 1;
  }

  INITCOMMONCONTROLSEX controls;
  controls.dwSize = sizeof(controls);
  controls.dwICC = ICC_PROGRESS_CLASS;
  InitCommonControlsEx(&controls);

  WNDCLASSW window_class;
  ZeroMemory(&window_class, sizeof(window_class));
  window_class.lpfnWndProc = window_proc;
  window_class.hInstance = instance;
  window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
  window_class.lpszClassName = L"VideoCompareUpdate";
  RegisterClassW(&window_class);

  const int width = 440;
  const int height = 130;
  RECT frame = {0, 0, width, height};
  const DWORD style = WS_CAPTION | WS_POPUP;  // no close box: the update is not abandoned half way
  AdjustWindowRect(&frame, style, FALSE);
  const int x = (GetSystemMetrics(SM_CXSCREEN) - (frame.right - frame.left)) / 2;
  const int y = (GetSystemMetrics(SM_CYSCREEN) - (frame.bottom - frame.top)) / 2;
  const std::wstring title = utf8_to_wide("Updating video-compare to " + g_shared.request.version);
  HWND window = CreateWindowExW(WS_EX_TOPMOST, window_class.lpszClassName, title.c_str(), style, x, y, frame.right - frame.left, frame.bottom - frame.top, nullptr, nullptr, instance, nullptr);
  if (window == nullptr) {
    return 3;
  }
  g_label = CreateWindowExW(0, L"STATIC", L"Starting...", WS_CHILD | WS_VISIBLE | SS_LEFT, 20, 22, width - 40, 22, window, nullptr, instance, nullptr);
  g_bar = CreateWindowExW(0, PROGRESS_CLASSW, nullptr, WS_CHILD | WS_VISIBLE, 20, 58, width - 40, 22, window, nullptr, instance, nullptr);
  SendMessageW(g_bar, PBM_SETRANGE32, 0, 100);
  HFONT font = reinterpret_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
  SendMessageW(g_label, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
  ShowWindow(window, SW_SHOWNORMAL);
  UpdateWindow(window);

  std::thread(worker, window).detach();

  MSG message;
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  return g_shared.result.ok ? 0 : 1;
}
