// Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#include "theme.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <objidl.h>
#include <uxtheme.h>
#include <algorithm>
#include <map>
#include <string>
#include <vector>
namespace Gdiplus { using std::max; using std::min; }
#include <gdiplus.h>

namespace theme {
HFONT body, strong, big, hero;
namespace {
int g_dpi = 96;
int S(int v) { return MulDiv(v, g_dpi, 96); }
constexpr wchar_t kColorProp[] = L"KiwiColor", kAccentProp[] = L"KiwiAccent";

struct Card { std::wstring title; RECT r; };
struct Field { HWND edit; RECT r; };
struct Layout { std::vector<Card> cards; std::vector<Field> fields; HWND tips = nullptr; UINT_PTR tipId = 1; };
std::map<HWND, Layout> g_layouts;

HBRUSH brush(COLORREF c) {
    static std::map<COLORREF, HBRUSH> all;
    HBRUSH& b = all[c];
    if (!b) b = CreateSolidBrush(c);
    return b;
}
COLORREF colorOf(HWND h, COLORREF def) {
    auto v = (ULONG_PTR)GetPropW(h, kColorProp);
    return v ? (COLORREF)(v - 1) : def;
}
Gdiplus::Color gp(COLORREF c) { return Gdiplus::Color(GetRValue(c), GetGValue(c), GetBValue(c)); }

// A rounded box with smooth edges; border may equal fill.
void roundBox(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF border) {
    using namespace Gdiplus;
    const float x = (float)r.left, y = (float)r.top, w = (float)(r.right - r.left - 1), h = (float)(r.bottom - r.top - 1);
    if (w <= 0 || h <= 0) return;
    const float d = std::min({2.f * radius, w, h});
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    GraphicsPath p;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
    SolidBrush b(gp(fill));
    g.FillPath(&b, &p);
    Pen pen(gp(border), 1.f);
    g.DrawPath(&pen, &p);
}
void strokes(HDC dc, std::initializer_list<POINT> pts, float width, COLORREF c) {
    using namespace Gdiplus;
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    Pen pen(gp(c), width);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    pen.SetLineJoin(LineJoinRound);
    std::vector<Point> v;
    for (auto& p : pts) v.push_back({p.x, p.y});
    g.DrawLines(&pen, v.data(), (int)v.size());
}
void textOut(HDC dc, HFONT f, const std::wstring& s, RECT r, COLORREF c, UINT flags) {
    HGDIOBJ o = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, s.c_str(), -1, &r, flags | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, o);
}
std::wstring textOf(HWND h) {
    std::wstring s(GetWindowTextLengthW(h) + 1, 0);
    s.resize(GetWindowTextW(h, s.data(), (int)s.size()));
    return s;
}
// What lies behind a control: a card or the bare window.
COLORREF behind(HWND child) {
    HWND p = GetParent(child);
    RECT r;
    GetWindowRect(child, &r);
    MapWindowPoints(nullptr, p, (POINT*)&r, 2);
    auto it = g_layouts.find(p);
    if (it != g_layouts.end())
        for (auto& c : it->second.cards) if (PtInRect(&c.r, {r.left, r.top})) return kCard;
    return kBack;
}
template <class F> void buffered(HDC dc, const RECT& r, F draw) {
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bm = CreateCompatibleBitmap(dc, r.right, r.bottom);
    HGDIOBJ o = SelectObject(mem, bm);
    draw(mem);
    BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, o);
    DeleteObject(bm);
    DeleteDC(mem);
}

void drawParent(HDC dc, const RECT& all, const Layout& lay) {
    FillRect(dc, &all, brush(kBack));
    for (auto& c : lay.cards) {
        roundBox(dc, c.r, S(8), kCard, RGB(56, 56, 56));
        RECT t{c.r.left + S(16), c.r.top + S(8), c.r.right - S(16), c.r.top + S(30)};
        textOut(dc, strong, c.title, t, kText, DT_LEFT);
    }
    for (auto& f : lay.fields) {
        roundBox(dc, f.r, S(4), kField, kLine);
        if (GetFocus() == f.edit) {
            RECT u{f.r.left + S(3), f.r.bottom - S(2), f.r.right - S(3), f.r.bottom};
            FillRect(dc, &u, brush(kAccent));
        }
    }
}

LRESULT drawButton(NMCUSTOMDRAW* n) {
    if (n->dwDrawStage != CDDS_PREPAINT) return CDRF_DODEFAULT;
    HWND h = n->hdr.hwndFrom;
    HDC dc = n->hdc;
    RECT r;
    GetClientRect(h, &r);
    const LONG st = GetWindowLongW(h, GWL_STYLE);
    const bool box = (st & BS_TYPEMASK) == BS_AUTOCHECKBOX, push = !box || (st & BS_PUSHLIKE);
    const bool on = box && SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool off = !IsWindowEnabled(h), hot = n->uItemState & CDIS_HOT, down = n->uItemState & CDIS_SELECTED;
    const bool focus = (n->uItemState & CDIS_FOCUS) && (n->uItemState & CDIS_SHOWKEYBOARDCUES);
    FillRect(dc, &r, brush(behind(h)));
    if (push) {
        const bool acc = !off && (on || GetPropW(h, kAccentProp));
        const COLORREF fill = acc ? (down ? RGB(76, 165, 205) : hot ? RGB(86, 186, 231) : kAccent)
                            : off ? RGB(48, 48, 48) : down ? RGB(46, 46, 46) : hot ? RGB(68, 68, 68) : kField;
        roundBox(dc, r, S(4), fill, focus ? kText : acc ? fill : kLine);
        textOut(dc, body, textOf(h), r, off ? kOff : acc ? RGB(0, 0, 0) : kText, DT_CENTER);
    } else {
        const int d = S(18), y = (r.bottom - d) / 2;
        RECT b{0, y, d, y + d};
        const COLORREF fill = on ? (off ? kOff : kAccent) : hot ? RGB(68, 68, 68) : kField;
        roundBox(dc, b, S(4), fill, on ? fill : off ? kLine : RGB(150, 150, 150));
        if (on) strokes(dc, {{S(5), y + S(9)}, {S(8), y + S(12)}, {S(13), y + S(6)}}, 1.6f * g_dpi / 96, RGB(0, 0, 0));
        RECT t{d + S(8), 0, r.right, r.bottom};
        textOut(dc, body, textOf(h), t, off ? kOff : kText, DT_LEFT);
        if (focus) { RECT f{d + S(5), 0, r.right, r.bottom}; DrawFocusRect(dc, &f); }
    }
    return CDRF_SKIPDEFAULT;
}

LRESULT drawSlider(NMCUSTOMDRAW* n) {
    if (n->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    if (n->dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
    HWND h = n->hdr.hwndFrom;
    RECT t;
    SendMessageW(h, TBM_GETTHUMBRECT, 0, (LPARAM)&t);
    const int cx = (t.left + t.right) / 2, cy = (t.top + t.bottom) / 2;
    if (n->dwItemSpec == TBCD_CHANNEL) {
        RECT all;  // the control only clears where the knob was, which leaves traces of its smooth edge
        GetClientRect(h, &all);
        FillRect(n->hdc, &all, brush(behind(h)));
        RECT c{n->rc.left, cy - S(2), n->rc.right, cy + S(2)}, f = c;
        roundBox(n->hdc, c, S(2), RGB(140, 140, 140), RGB(140, 140, 140));
        f.right = cx;
        roundBox(n->hdc, f, S(2), kAccent, kAccent);
    } else if (n->dwItemSpec == TBCD_THUMB) {
        const int a = std::min(S(9), (int)(t.bottom - t.top) / 2 - S(1)), b = (n->uItemState & CDIS_SELECTED) ? S(4) : S(5);
        roundBox(n->hdc, {cx - a, cy - a, cx + a, cy + a}, a, kLine, kLine);
        roundBox(n->hdc, {cx - b, cy - b, cx + b, cy + b}, b, kAccent, kAccent);
    }
    return CDRF_SKIPDEFAULT;
}

LRESULT CALLBACK comboProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    switch (m) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT r;
            GetClientRect(h, &r);
            COMBOBOXINFO ci{sizeof ci};
            GetComboBoxInfo(h, &ci);
            const bool list = (GetWindowLongW(h, GWL_STYLE) & 3) == CBS_DROPDOWNLIST;
            if (!list && ci.hwndItem) {  // the edit box paints itself
                RECT e;
                GetWindowRect(ci.hwndItem, &e);
                MapWindowPoints(nullptr, h, (POINT*)&e, 2);
                ExcludeClipRect(dc, e.left, e.top, e.right, e.bottom);
            }
            buffered(dc, r, [&](HDC d) {
                HWND f = GetFocus();
                const bool on = IsWindowEnabled(h), focus = f && (f == h || f == ci.hwndItem);
                FillRect(d, &r, brush(behind(h)));
                roundBox(d, r, S(4), kField, focus ? kAccent : kLine);
                const int x = r.right - S(16), y = r.bottom / 2;
                strokes(d, {{x - S(4), y - S(2)}, {x, y + S(2)}, {x + S(4), y - S(2)}}, 1.2f * g_dpi / 96, on ? kDim : kOff);
                RECT t{S(10), 0, r.right - S(26), r.bottom};
                if (list) textOut(d, body, textOf(h), t, on ? kText : kOff, DT_LEFT);
            });
            EndPaint(h, &ps);
            return 0;
        }
        case WM_NCDESTROY: RemoveWindowSubclass(h, comboProc, id); break;
        // The control may draw its own version directly while handling these, so repaint afterwards.
        case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MOUSEMOVE: case WM_MOUSELEAVE:
        case WM_KEYDOWN: case WM_MOUSEWHEEL: case WM_COMMAND: case CB_SETCURSEL: case CB_RESETCONTENT: case CB_SHOWDROPDOWN: {
            LRESULT v = DefSubclassProc(h, m, w, l);
            if (m != WM_MOUSEMOVE) InvalidateRect(h, nullptr, FALSE);
            return v;
        }
    }
    return DefSubclassProc(h, m, w, l);
}

// A list view gets its column headings' notifications; the headings need their text made light.
LRESULT CALLBACK listProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    if (m == WM_NOTIFY && ((NMHDR*)l)->code == NM_CUSTOMDRAW && ((NMHDR*)l)->hwndFrom == ListView_GetHeader(h)) {
        auto* n = (NMCUSTOMDRAW*)l;
        if (n->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        if (n->dwDrawStage == CDDS_ITEMPREPAINT) SetTextColor(n->hdc, kText);
        return CDRF_DODEFAULT;
    }
    if (m == WM_NCDESTROY) RemoveWindowSubclass(h, listProc, id);
    return DefSubclassProc(h, m, w, l);
}

LRESULT CALLBACK meterProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case PBM_SETPOS:
            if (GetWindowLongPtrW(h, GWLP_USERDATA) != (LONG_PTR)w) {
                SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)w);
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT r;
            GetClientRect(h, &r);
            buffered(dc, r, [&](HDC d) {
                FillRect(d, &r, brush(behind(h)));
                roundBox(d, r, r.bottom / 2, kLine, kLine);
                RECT f = r;
                f.right = MulDiv(r.right, (int)std::clamp<LONG_PTR>(GetWindowLongPtrW(h, GWLP_USERDATA), 0, 100), 100);
                const COLORREF c = colorOf(h, kAccent);
                if (f.right > 1) roundBox(d, f, r.bottom / 2, c, c);
            });
            EndPaint(h, &ps);
            return 0;
        }
    }
    return DefWindowProcW(h, m, w, l);
}

HFONT font(int px, int weight) {
    static const wchar_t* face = [] {  // Windows 11's own font, or Windows 10's
        HDC dc = GetDC(nullptr);
        LOGFONTW q{};
        q.lfCharSet = DEFAULT_CHARSET;
        wcscpy_s(q.lfFaceName, L"Segoe UI Variable Text");
        bool found = false;
        EnumFontFamiliesExW(dc, &q, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) { *(bool*)p = true; return 0; }, (LPARAM)&found, 0);
        ReleaseDC(nullptr, dc);
        return found ? L"Segoe UI Variable Text" : L"Segoe UI";
    }();
    return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
}
}  // namespace

void init(HINSTANCE inst, int dpi) {
    g_dpi = dpi;
    ULONG_PTR token;
    Gdiplus::GdiplusStartupInput in;
    Gdiplus::GdiplusStartup(&token, &in, nullptr);
    body = font(13, FW_NORMAL);
    strong = font(14, FW_SEMIBOLD);
    big = font(16, FW_SEMIBOLD);
    hero = font(26, FW_SEMIBOLD);
    // Dark scroll bars and menus have no documented switch; without it they are merely light.
    if (HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
        if (HMODULE nt = GetModuleHandleW(L"ntdll.dll")) {
            OSVERSIONINFOW v{sizeof v};
            auto ver = (LONG(WINAPI*)(OSVERSIONINFOW*))(void*)GetProcAddress(nt, "RtlGetVersion");
            if (ver && !ver(&v) && v.dwBuildNumber >= 18362)
                if (auto mode = (int(WINAPI*)(int))(void*)GetProcAddress(ux, MAKEINTRESOURCEA(135))) mode(2);
        }
    WNDCLASSW wc{};
    wc.lpfnWndProc = meterProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kMeter;
    RegisterClassW(&wc);
}
void dressWindow(HWND h) {  // older Windows versions ignore what they don't know
    BOOL dark = TRUE;
    DwmSetWindowAttribute(h, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    int mica = 2;
    DwmSetWindowAttribute(h, 38 /* DWMWA_SYSTEMBACKDROP_TYPE */, &mica, sizeof mica);
}
void card(HWND p, const wchar_t* title, const RECT& r) { g_layouts[p].cards.push_back({title, r}); }
void field(HWND p, HWND e, const RECT& r) {
    HDC dc = GetDC(e);
    HGDIOBJ o = SelectObject(dc, body);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, o);
    ReleaseDC(e, dc);
    SetWindowPos(e, nullptr, r.left + S(8), r.top + (r.bottom - r.top - tm.tmHeight) / 2, r.right - r.left - S(16), tm.tmHeight, SWP_NOZORDER);
    g_layouts[p].fields.push_back({e, r});
}
void dressCombo(HWND h, int height) {
    RECT r;
    SendMessageW(h, CB_SETITEMHEIGHT, (WPARAM)-1, height - S(6));
    GetWindowRect(h, &r);
    SendMessageW(h, CB_SETITEMHEIGHT, (WPARAM)-1, height - S(6) + height - (r.bottom - r.top));
    SendMessageW(h, CB_SETITEMHEIGHT, 0, S(22));
    COMBOBOXINFO ci{sizeof ci};
    if (GetComboBoxInfo(h, &ci)) {
        dressScroll(ci.hwndList);
        if (ci.hwndItem && ci.hwndItem != h) {
            GetClientRect(h, &r);
            HDC dc = GetDC(h);
            HGDIOBJ o = SelectObject(dc, body);
            TEXTMETRICW tm;
            GetTextMetricsW(dc, &tm);
            SelectObject(dc, o);
            ReleaseDC(h, dc);
            SetWindowPos(ci.hwndItem, nullptr, S(8), (r.bottom - tm.tmHeight) / 2, r.right - S(36), tm.tmHeight, SWP_NOZORDER);
        }
    }
    SetWindowSubclass(h, comboProc, 1, 0);
}
void dressScroll(HWND h) { SetWindowTheme(h, L"DarkMode_Explorer", nullptr); }
void dressList(HWND v) {
    dressScroll(v);
    SetWindowTheme(ListView_GetHeader(v), L"DarkMode_ItemsView", nullptr);
    ListView_SetBkColor(v, kCard);
    ListView_SetTextBkColor(v, kCard);
    ListView_SetTextColor(v, kText);
    SetWindowSubclass(v, listProc, 1, 0);
}
void tip(HWND c, const wchar_t* text, int left) {
    HWND p = GetParent(c);
    Layout& lay = g_layouts[p];
    if (!lay.tips) {
        lay.tips = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT,
                                   CW_USEDEFAULT, CW_USEDEFAULT, p, nullptr, nullptr, nullptr);
        dressScroll(lay.tips);
        SendMessageW(lay.tips, WM_SETFONT, (WPARAM)body, FALSE);
        SendMessageW(lay.tips, TTM_SETMAXTIPWIDTH, 0, S(340));
        SendMessageW(lay.tips, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);
    }
    TTTOOLINFOW t{sizeof t};
    t.hwnd = p;
    t.lpszText = const_cast<wchar_t*>(text);
    auto direct = [&](HWND h) {
        t.uFlags = TTF_SUBCLASS | TTF_IDISHWND;
        t.uId = (UINT_PTR)h;
        SendMessageW(lay.tips, TTM_ADDTOOLW, 0, (LPARAM)&t);
    };
    direct(c);
    COMBOBOXINFO ci{sizeof ci};
    wchar_t cls[32] = L"";
    GetClassNameW(c, cls, 32);
    if (!_wcsicmp(cls, WC_COMBOBOXW) && GetComboBoxInfo(c, &ci) && ci.hwndItem && ci.hwndItem != c) direct(ci.hwndItem);
    // Over labels and greyed-out controls the mouse belongs to the parent, so it gets the same area too.
    GetWindowRect(c, &t.rect);
    MapWindowPoints(nullptr, p, (POINT*)&t.rect, 2);
    for (auto& f : lay.fields) if (f.edit == c) t.rect = f.r;
    t.rect.left -= S(left);
    t.uFlags = TTF_SUBCLASS;
    t.uId = lay.tipId++;
    SendMessageW(lay.tips, TTM_ADDTOOLW, 0, (LPARAM)&t);
}
HBITMAP picture(int resource, int w, int h) {
    HBITMAP out = nullptr;
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(resource), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    HGLOBAL data = r ? LoadResource(nullptr, r) : nullptr;
    const DWORD size = r ? SizeofResource(nullptr, r) : 0;
    HGLOBAL copy = data ? GlobalAlloc(GMEM_MOVEABLE, size) : nullptr;
    if (!copy) return nullptr;
    memcpy(GlobalLock(copy), LockResource(data), size);
    GlobalUnlock(copy);
    IStream* s = nullptr;
    if (FAILED(CreateStreamOnHGlobal(copy, TRUE, &s))) { GlobalFree(copy); return nullptr; }
    {
        Gdiplus::Bitmap src(s), dst(w, h, PixelFormat32bppRGB);
        Gdiplus::Graphics g(&dst);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        if (src.GetLastStatus() == Gdiplus::Ok && g.DrawImage(&src, 0, 0, w, h) == Gdiplus::Ok) dst.GetHBITMAP(Gdiplus::Color(32, 32, 32), &out);
    }
    s->Release();
    return out;
}
void setAccent(HWND h) { SetPropW(h, kAccentProp, (HANDLE)1); }
void setColor(HWND h, COLORREF c) {
    if (colorOf(h, CLR_INVALID) == c) return;
    SetPropW(h, kColorProp, (HANDLE)((ULONG_PTR)c + 1));
    InvalidateRect(h, nullptr, TRUE);
}

bool handle(HWND h, UINT m, WPARAM w, LPARAM l, LRESULT& res) {
    switch (m) {
        case WM_ERASEBKGND: res = 1; return true;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT r;
            GetClientRect(h, &r);
            buffered(dc, r, [&](HDC d) { drawParent(d, r, g_layouts[h]); });
            EndPaint(h, &ps);
            res = 0;
            return true;
        }
        case WM_CTLCOLORSTATIC: case WM_CTLCOLORBTN: {
            const COLORREF b = behind((HWND)l);
            SetTextColor((HDC)w, colorOf((HWND)l, kText));
            SetBkColor((HDC)w, b);
            res = (LRESULT)brush(b);
            return true;
        }
        case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX:
            SetTextColor((HDC)w, kText);
            SetBkColor((HDC)w, kField);
            res = (LRESULT)brush(kField);
            return true;
        case WM_NOTIFY: {
            auto* n = (NMHDR*)l;
            if (n->code != NM_CUSTOMDRAW) return false;
            wchar_t cls[32] = L"";
            GetClassNameW(n->hwndFrom, cls, 32);
            if (!_wcsicmp(cls, WC_BUTTONW)) res = drawButton((NMCUSTOMDRAW*)l);
            else if (!_wcsicmp(cls, TRACKBAR_CLASSW)) res = drawSlider((NMCUSTOMDRAW*)l);
            else return false;
            return true;
        }
        case WM_COMMAND:  // the frame around a text box shows which one has the focus
            if (l && (HIWORD(w) == EN_SETFOCUS || HIWORD(w) == EN_KILLFOCUS))
                for (auto& f : g_layouts[h].fields) if (f.edit == (HWND)l) InvalidateRect(h, &f.r, FALSE);
            return false;
        case WM_LBUTTONDOWN:
            for (auto& f : g_layouts[h].fields) if (PtInRect(&f.r, {(short)LOWORD(l), (short)HIWORD(l)})) SetFocus(f.edit);
            return false;
        case WM_DESTROY: g_layouts.erase(h); return false;
    }
    return false;
}
}  // namespace theme
