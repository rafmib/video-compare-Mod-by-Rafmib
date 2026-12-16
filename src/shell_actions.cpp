#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// Windows headers come before SDL's (SDL pulls in windows.h with other settings). commdlg.h (GetSaveFileNameW) and shellapi.h
// (ShellExecuteW) come after windows.h.
#include <commdlg.h>
#include <shellapi.h>
#endif
#include "shell_actions.h"
extern "C" {
#include <SDL2/SDL_syswm.h>
}

#ifdef _WIN32
namespace {

std::wstring widen_utf8(const std::string& text) {
  if (text.empty()) {
    return std::wstring();
  }
  const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring result(static_cast<size_t>(count), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &result[0], count);
  return result;
}

std::string narrow_utf8_text(const wchar_t* text) {
  const int length = static_cast<int>(wcslen(text));
  if (length == 0) {
    return std::string();
  }
  const int count = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
  std::string result(static_cast<size_t>(count), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, length, &result[0], count, nullptr, nullptr);
  return result;
}

HWND native_window(SDL_Window* parent) {
  if (parent == nullptr) {
    return nullptr;
  }
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  if (SDL_GetWindowWMInfo(parent, &info) == SDL_TRUE && info.subsystem == SDL_SYSWM_WINDOWS) {
    return info.info.win.window;
  }
  return nullptr;
}

}  // namespace
#endif

bool native_shell_actions_available() {
#ifdef _WIN32
  return true;
#else
  return false;
#endif
}

std::string pick_options_file_save_path(SDL_Window* parent, const std::string& default_name) {
#ifdef _WIN32
  wchar_t buffer[4096] = {0};
  const std::wstring name = widen_utf8(default_name);
  wcsncpy(buffer, name.c_str(), (sizeof(buffer) / sizeof(buffer[0])) - 1);
  // Filter pairs end with a double NUL.
  static const wchar_t FILTER[] = L"Options files (*.opt)\0*.opt\0All files (*.*)\0*.*\0";
  OPENFILENAMEW dialog;
  ZeroMemory(&dialog, sizeof(dialog));
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = native_window(parent);
  dialog.lpstrFilter = FILTER;
  dialog.nFilterIndex = 1;
  dialog.lpstrFile = buffer;
  dialog.nMaxFile = static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0]));
  dialog.lpstrDefExt = L"opt";
  dialog.lpstrTitle = L"Export the settings as an options file";
  dialog.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR;
  if (GetSaveFileNameW(&dialog) == 0) {
    return std::string();
  }
  return narrow_utf8_text(buffer);
#else
  (void)parent;
  (void)default_name;
  return std::string();
#endif
}

bool open_folder_in_shell(const std::string& folder) {
#ifdef _WIN32
  if (folder.empty()) {
    return false;
  }
  const std::wstring wide = widen_utf8(folder);
  const HINSTANCE result = ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  return reinterpret_cast<INT_PTR>(result) > 32;
#else
  (void)folder;
  return false;
#endif
}
