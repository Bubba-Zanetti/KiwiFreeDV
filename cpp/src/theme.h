// The app's look: a dark theme in the style of Windows 11 (Fluent). Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#pragma once
#include <windows.h>

namespace theme {
constexpr COLORREF kBack = RGB(32, 32, 32), kCard = RGB(43, 43, 43), kField = RGB(55, 55, 55), kLine = RGB(70, 70, 70),
                   kText = RGB(255, 255, 255), kDim = RGB(180, 180, 180), kOff = RGB(120, 120, 120),
                   kAccent = RGB(96, 205, 255), kGood = RGB(108, 203, 95), kWarn = RGB(252, 210, 60), kBad = RGB(255, 120, 120);
extern HFONT body, strong, big, hero;

void init(HINSTANCE inst, int dpi);
void dressWindow(HWND h);                                     // dark title bar with Mica; call before showing
void card(HWND parent, const wchar_t* title, const RECT& r);  // painted by the parent, in pixels
void field(HWND parent, HWND edit, const RECT& r);            // puts a borderless edit box in a rounded frame
void dressCombo(HWND combo, int height);
void dressScroll(HWND h);                                     // dark scroll bars
void dressList(HWND listView);
// Help shown when the mouse rests on a control. `left` widens the area to take in its label.
void tip(HWND control, const wchar_t* text, int left = 0);
HBITMAP picture(int resource, int w, int h);                  // a JPEG in the exe, scaled; the caller deletes it
void setAccent(HWND h);                                       // the main button of a window
void setColor(HWND h, COLORREF c);                            // text of a label, or bar of a meter
// Call first in a window procedure. True means the message is dealt with and `result` is the answer.
bool handle(HWND h, UINT m, WPARAM w, LPARAM l, LRESULT& result);
constexpr wchar_t kMeter[] = L"KiwiMeter";                    // window class; takes PBM_SETPOS, 0 to 100
}  // namespace theme
