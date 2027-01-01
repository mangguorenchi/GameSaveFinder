#include "dark_ui.h"
#include <dwmapi.h>
#include <uxtheme.h>
#include <vsstyle.h>

namespace {

enum PreferredAppMode {
    Default = 0,
    AllowDark = 1,
    ForceDark = 2,
    ForceLight = 3,
    Max = 4
};

using fnSetPreferredAppMode = PreferredAppMode(WINAPI*)(PreferredAppMode);
using fnAllowDarkModeForWindow = bool(WINAPI*)(HWND, bool);
using fnFlushMenuThemes = void(WINAPI*)();

fnAllowDarkModeForWindow g_AllowDarkModeForWindow = nullptr;

// Structures for WM_UAHDRAWMENU / WM_UAHDRAWMENUITEM
struct UAHMENU {
    HMENU hmenu;
    HDC hdc;
    DWORD dwFlags;
};

struct UAHMENUITEMMETRICS {
    union {
        struct {
            DWORD cx;
            DWORD cy;
        } rgsizeBar[2];
        struct {
            DWORD cx;
            DWORD cy;
        } rgsizePopup[4];
    };
};

struct UAHMENUPOPUPMETRICS {
    DWORD rgcx[4];
    DWORD fUpdateMaxWidths : 2;
};

struct UAHMENUITEM {
    int iPosition;
    UAHMENUITEMMETRICS umim;
    UAHMENUPOPUPMETRICS umpm;
};

struct UAHDRAWMENUITEM {
    DRAWITEMSTRUCT dis;
    UAHMENU um;
    UAHMENUITEM umi;
};

HBRUSH g_menuBgBrush = nullptr;
HBRUSH g_menuHotBrush = nullptr;

} // namespace

namespace DarkTheme {

void InitAppDarkMode() {
    HMODULE hUx = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (hUx) {
        auto setMode = reinterpret_cast<fnSetPreferredAppMode>(reinterpret_cast<void*>(GetProcAddress(hUx, MAKEINTRESOURCEA(135))));
        auto flushMenu = reinterpret_cast<fnFlushMenuThemes>(reinterpret_cast<void*>(GetProcAddress(hUx, MAKEINTRESOURCEA(136))));
        g_AllowDarkModeForWindow = reinterpret_cast<fnAllowDarkModeForWindow>(reinterpret_cast<void*>(GetProcAddress(hUx, MAKEINTRESOURCEA(133))));
        if (setMode) setMode(ForceDark);
        if (flushMenu) flushMenu();
    }
    if (!g_menuBgBrush) g_menuBgBrush = CreateSolidBrush(kBgMain);
    if (!g_menuHotBrush) g_menuHotBrush = CreateSolidBrush(RGB(56, 56, 56));
}

void ApplyDarkTitleBar(HWND hwnd) {
    BOOL dark = TRUE;
    // DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Win10 2004+ / Win11), fallback 19 (Win10 1903)
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
    }
    if (g_AllowDarkModeForWindow) {
        g_AllowDarkModeForWindow(hwnd, true);
    }
}

void ApplyDarkControlTheme(HWND hwnd, const wchar_t* themeName) {
    if (!hwnd) return;
    if (g_AllowDarkModeForWindow) {
        g_AllowDarkModeForWindow(hwnd, true);
    }
    SetWindowTheme(hwnd, themeName, nullptr);
}

void PaintDarkMenuBarBottomLine(HWND hwnd) {
    MENUBARINFO mbi{};
    mbi.cbSize = sizeof(mbi);
    if (!GetMenuBarInfo(hwnd, OBJID_MENU, 0, &mbi)) return;

    RECT rcWin{};
    GetWindowRect(hwnd, &rcWin);
    RECT rcClient{};
    GetClientRect(hwnd, &rcClient);
    MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&rcClient), 2);

    // Draw dark line covering the gap between menu bar bottom and client area top
    RECT rcLine{};
    rcLine.left = rcClient.left - rcWin.left;
    rcLine.right = rcClient.right - rcWin.left;
    rcLine.top = mbi.rcBar.bottom - rcWin.top;
    rcLine.bottom = rcClient.top - rcWin.top;
    if (rcLine.bottom <= rcLine.top) {
        rcLine.bottom = rcLine.top + 1;
    }

    HDC hdc = GetWindowDC(hwnd);
    if (hdc) {
        HBRUSH br = CreateSolidBrush(kBorder);
        FillRect(hdc, &rcLine, br);
        DeleteObject(br);
        ReleaseDC(hwnd, hdc);
    }
}

bool HandleDarkMenuBarMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT& lResult) {
    switch (msg) {
        case WM_UAHDRAWMENU: {
            auto* pUDM = reinterpret_cast<UAHMENU*>(lParam);
            MENUBARINFO mbi{};
            mbi.cbSize = sizeof(mbi);
            if (GetMenuBarInfo(hwnd, OBJID_MENU, 0, &mbi)) {
                RECT rcWin{};
                GetWindowRect(hwnd, &rcWin);
                RECT rcBar = mbi.rcBar;
                OffsetRect(&rcBar, -rcWin.left, -rcWin.top);
                rcBar.bottom += 1;
                FillRect(pUDM->hdc, &rcBar, g_menuBgBrush);
            }
            lResult = 0;
            return true;
        }
        case WM_UAHDRAWMENUITEM: {
            auto* pUDMI = reinterpret_cast<UAHDRAWMENUITEM*>(lParam);
            wchar_t text[128]{};
            MENUITEMINFOW mii{};
            mii.cbSize = sizeof(mii);
            mii.fMask = MIIM_STRING;
            mii.dwTypeData = text;
            mii.cch = _countof(text) - 1;
            GetMenuItemInfoW(pUDMI->um.hmenu, pUDMI->umi.iPosition, TRUE, &mii);

            bool hot = (pUDMI->dis.itemState & (ODS_HOTLIGHT | ODS_SELECTED)) != 0;
            bool disabled = (pUDMI->dis.itemState & (ODS_INACTIVE | ODS_DISABLED)) != 0;

            FillRect(pUDMI->um.hdc, &pUDMI->dis.rcItem, hot ? g_menuHotBrush : g_menuBgBrush);
            SetBkMode(pUDMI->um.hdc, TRANSPARENT);
            SetTextColor(pUDMI->um.hdc, disabled ? kTextMuted : kTextPrimary);

            DWORD dtFlags = DT_CENTER | DT_SINGLELINE | DT_VCENTER;
            if (pUDMI->dis.itemState & ODS_NOACCEL) dtFlags |= DT_HIDEPREFIX;

            // Use system menu font (scaled cleanly)
            NONCLIENTMETRICSW ncm{};
            ncm.cbSize = sizeof(ncm);
            HFONT hFont = nullptr;
            HFONT hOld = nullptr;
            if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
                hFont = CreateFontIndirectW(&ncm.lfMenuFont);
                if (hFont) hOld = (HFONT)SelectObject(pUDMI->um.hdc, hFont);
            }
            DrawTextW(pUDMI->um.hdc, text, -1, &pUDMI->dis.rcItem, dtFlags);
            if (hFont) {
                SelectObject(pUDMI->um.hdc, hOld);
                DeleteObject(hFont);
            }

            lResult = 0;
            return true;
        }
        default:
            return false;
    }
}

} // namespace DarkTheme
