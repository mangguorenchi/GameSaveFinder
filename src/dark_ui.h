#pragma once
#include "common.h"

// Undocumented Win32 UAH menu bar dark-mode messages (used by Notepad++, Everything, Geek Uninstaller)
#ifndef WM_UAHDESTROYWINDOW
#define WM_UAHDESTROYWINDOW     0x0090
#define WM_UAHDRAWMENU          0x0091
#define WM_UAHDRAWMENUITEM      0x0092
#define WM_UAHINITMENU          0x0093
#define WM_UAHMEASUREMENUITEM   0x0094
#define WM_UAHNCPAINTMENUPOPUP  0x0095
#endif

namespace DarkTheme {

// Geek Uninstaller dark palette
constexpr COLORREF kBgMain          = RGB(32, 32, 32);    // #202020
constexpr COLORREF kBgAlt           = RGB(35, 35, 35);    // #232323
constexpr COLORREF kBgHeader        = RGB(32, 32, 32);    // #202020
constexpr COLORREF kBgHover         = RGB(74, 74, 74);    // #4A4A4A
constexpr COLORREF kBgSelected      = RGB(217, 81, 42);   // #D9512A (Geek signature orange!)
constexpr COLORREF kBgSearch        = RGB(38, 38, 38);    // #262626
constexpr COLORREF kBgStatus        = RGB(34, 34, 34);    // #222222
constexpr COLORREF kBorder          = RGB(64, 64, 64);    // #404040
constexpr COLORREF kTextPrimary     = RGB(232, 232, 232); // #E8E8E8
constexpr COLORREF kTextMuted       = RGB(145, 145, 145); // #919191
constexpr COLORREF kTextCracked     = RGB(230, 175, 95);  // #E6AF5F
constexpr COLORREF kTextSelected    = RGB(255, 255, 255); // #FFFFFF
constexpr COLORREF kTextSelMuted    = RGB(255, 214, 198); // #FFD6C6

void InitAppDarkMode();
void ApplyDarkTitleBar(HWND hwnd);
void ApplyDarkControlTheme(HWND hwnd, const wchar_t* themeName = L"DarkMode_Explorer");

// Handle dark menu bar rendering in main WndProc. Returns true if message was handled.
bool HandleDarkMenuBarMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT& lResult);
// Paint over the 1px bright line Win32 draws under menu bar
void PaintDarkMenuBarBottomLine(HWND hwnd);

} // namespace DarkTheme
