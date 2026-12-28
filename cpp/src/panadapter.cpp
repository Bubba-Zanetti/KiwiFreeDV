// Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#include "panadapter.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>

static COLORREF heat(float v) {  // 0..1 -> black, blue, cyan, yellow, red
    static const float c[5][3] = {{0, 0, 24}, {0, 40, 160}, {0, 200, 220}, {250, 230, 40}, {255, 40, 20}};
    v = std::clamp(v, 0.f, 1.f) * 4;
    int i = std::min(3, (int)v);
    float f = v - i;
    auto m = [&](int k) { return (int)(c[i][k] + f * (c[i + 1][k] - c[i][k])); };
    return RGB(m(2), m(1), m(0));  // byte order for a 32-bit DIB
}

HWND Panadapter::create(HWND parent, HINSTANCE inst, HFONT font, int x, int y, int w, int h) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"KiwiPanadapter";
    RegisterClassW(&wc);
    font_ = font;
    LOGFONTW lf{};
    GetObjectW(font, sizeof lf, &lf);
    px_ = std::max(1, (int)std::abs(lf.lfHeight) / 13);
    return CreateWindowExW(0, wc.lpszClassName, L"", WS_CHILD | WS_VISIBLE, x, y, w, h, parent, nullptr, inst, this);
}

void Panadapter::addRow(WaterfallRow r) {
    if (r.db.empty()) return;
    std::vector<float> s = r.db;
    std::nth_element(s.begin(), s.begin() + s.size() / 3, s.end());
    const float fl = s[s.size() / 3];
    const bool moved = std::abs(r.startKhz - avgStart_) > 1e-6 || std::abs(r.spanKhz - avgSpan_) > 1e-6 || avg_.size() != r.db.size();
    if (moved) avg_ = r.db;
    else for (size_t i = 0; i < avg_.size(); ++i) avg_[i] += 0.3f * (r.db[i] - avg_[i]);
    floor_ = rows_.empty() || moved ? fl : floor_ + 0.1f * (fl - floor_);
    start_ = avgStart_ = r.startKhz;
    span_ = avgSpan_ = r.spanKhz;
    if (wantSpan_ > 0 && wantSpan_ < r.spanKhz * 0.99) {
        span_ = wantSpan_;
        start_ = std::clamp(wantCentre_ - span_ / 2, r.startKhz, r.startKhz + r.spanKhz - span_);
    }
    msg_.clear();
    rows_.push_back(std::move(r));
    if (rows_.size() > 1000) rows_.erase(rows_.begin(), rows_.begin() + 200);
    InvalidateRect(h_, nullptr, FALSE);
}
void Panadapter::clear(const std::wstring& m) {
    rows_.clear();
    avg_.clear();
    span_ = 0;
    msg_ = m;
    InvalidateRect(h_, nullptr, FALSE);
}
void Panadapter::setTuning(const PanTuning& t) {
    if (drag_) return;
    t_ = t;
    InvalidateRect(h_, nullptr, FALSE);
}
void Panadapter::edges(double& a, double& b) const {
    a = t_.lsb ? t_.khz - t_.hi / 1000.0 : t_.khz + t_.lo / 1000.0;
    b = t_.lsb ? t_.khz - t_.lo / 1000.0 : t_.khz + t_.hi / 1000.0;
}
double Panadapter::khzAt(int x) const { return start_ + span_ * x / width_; }
int Panadapter::xAt(double k) const {
    return span_ > 0 ? (int)std::lround(std::clamp((k - start_) / span_, -1.0, 2.0) * width_) : -1;
}
int Panadapter::edgeNear(int x) const {
    if (span_ <= 0) return 0;
    double a, b;
    edges(a, b);
    int da = std::abs(x - xAt(a)), db = std::abs(x - xAt(b));
    return std::min(da, db) > 5 * px_ ? 0 : da < db ? 1 : 2;
}

void Panadapter::paint(HDC dc, int w, int h) {
    RECT all{0, 0, w, h};
    HBRUSH back = CreateSolidBrush(RGB(20, 20, 20));
    FillRect(dc, &all, back);
    DeleteObject(back);
    SelectObject(dc, font_);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(200, 200, 200));
    if (span_ <= 0 || rows_.empty()) {
        RECT t = all;
        DrawTextW(dc, msg_.c_str(), -1, &t, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
        all.top = (h - t.bottom) / 2;
        DrawTextW(dc, msg_.c_str(), -1, &all, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
        return;
    }
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    const int specH = h * 35 / 100, axisH = tm.tmHeight + 6, wfY = specH + axisH, wfH = h - wfY;
    const float lo = floor_ - 6, hi = floor_ + 54;

    // Passband shading, frequency grid and labels
    double a, b;
    edges(a, b);
    RECT pb{xAt(a), 0, std::max(xAt(b), xAt(a) + 1), specH};
    HBRUSH br = CreateSolidBrush(RGB(32, 56, 76));
    FillRect(dc, &pb, br);
    DeleteObject(br);
    SIZE lab{};
    GetTextExtentPoint32W(dc, L"00000.0  ", 9, &lab);
    double step = 1000;
    for (double s : {0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 20.0, 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0})
        if (s / span_ * w >= lab.cx) { step = s; break; }
    HPEN grid = CreatePen(PS_SOLID, 1, RGB(50, 50, 50)), trace = CreatePen(PS_SOLID, px_, RGB(96, 205, 255)),
         dial = CreatePen(PS_SOLID, px_, RGB(255, 80, 80)), edge = CreatePen(PS_SOLID, px_, RGB(120, 180, 240));
    HGDIOBJ oldPen = SelectObject(dc, grid);
    auto vline = [&](int x, int y0, int y1) { MoveToEx(dc, x, y0, nullptr); LineTo(dc, x, y1); };
    SetTextAlign(dc, TA_CENTER);
    for (double f = std::ceil(start_ / step) * step; f < start_ + span_; f += step) {
        vline(xAt(f), 0, specH);
        wchar_t t[32];
        swprintf_s(t, step < 1 ? L"%.1f" : L"%.0f", f);
        TextOutW(dc, xAt(f), specH + 3, t, (int)wcslen(t));
    }
    SetTextAlign(dc, TA_LEFT);
    for (float d = std::ceil(lo / 10) * 10; d < hi; d += 10) {
        int y = (int)(specH * (hi - d) / (hi - lo));
        MoveToEx(dc, 0, y, nullptr);
        LineTo(dc, w, y);
        if (((int)d) % 20 == 0) {
            wchar_t t[32];
            swprintf_s(t, L"%.0f", d);
            TextOutW(dc, 3, y, t, (int)wcslen(t));
        }
    }
    // Strongest bin under each pixel, so narrow signals aren't lost when zoomed out
    auto peak = [](const std::vector<float>& v, double p0, double p1) {
        int i = std::max(0, (int)p0), e = std::min((int)v.size() - 1, std::max((int)p0, (int)p1 - 1));
        float m = -999;
        for (; i <= e; ++i) m = std::max(m, v[i]);
        return m;
    };
    SelectObject(dc, trace);
    const double an = (double)avg_.size(), ak = an * span_ / (w * avgSpan_), ao = (start_ - avgStart_) / avgSpan_ * an;
    for (int x = 0; x < w; ++x) {
        int y = std::clamp((int)(specH * (hi - peak(avg_, ao + x * ak, ao + (x + 1) * ak)) / (hi - lo)), 0, specH - 1);
        if (x) LineTo(dc, x, y); else MoveToEx(dc, x, y, nullptr);
    }
    // Waterfall, newest at the top; older rows keep their own frequency position
    if (wfH > 0) {
        std::vector<COLORREF> px(size_t(w) * wfH, 0);
        for (int y = 0; y < wfH && y < (int)rows_.size(); ++y) {
            const WaterfallRow& r = rows_[rows_.size() - 1 - y];
            const double bins = (double)r.db.size(), k = bins * span_ / (w * r.spanKhz), o = (start_ - r.startKhz) / r.spanKhz * bins;
            for (int x = 0; x < w; ++x) {
                double p = o + x * k;
                if (p >= 0 && p < bins) px[size_t(y) * w + x] = heat((peak(r.db, p, p + k) - floor_) / 45);
            }
        }
        BITMAPINFO bi{{sizeof(BITMAPINFOHEADER), w, -wfH, 1, 32, BI_RGB}};
        SetDIBitsToDevice(dc, 0, wfY, w, wfH, 0, 0, 0, wfH, px.data(), &bi, DIB_RGB_COLORS);
    }
    SelectObject(dc, edge);
    vline(xAt(a), 0, h);
    vline(xAt(b), 0, h);
    SelectObject(dc, dial);
    vline(xAt(t_.khz), 0, h);
    SelectObject(dc, oldPen);
    for (HPEN p : {grid, trace, dial, edge}) DeleteObject(p);
}

LRESULT CALLBACK Panadapter::proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) {
        auto* self = (Panadapter*)((CREATESTRUCTW*)l)->lpCreateParams;
        self->h_ = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)self);
    }
    auto* self = (Panadapter*)GetWindowLongPtrW(h, GWLP_USERDATA);
    return self ? self->handle(m, w, l) : DefWindowProcW(h, m, w, l);
}

LRESULT Panadapter::handle(UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_SIZE: width_ = std::max(1, (int)LOWORD(l)); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            RECT r;
            HDC dc = BeginPaint(h_, &ps), mem = CreateCompatibleDC(dc);
            GetClientRect(h_, &r);
            HBITMAP bm = CreateCompatibleBitmap(dc, r.right, r.bottom);
            HGDIOBJ ob = SelectObject(mem, bm), of = GetCurrentObject(mem, OBJ_FONT);
            paint(mem, r.right, r.bottom);
            BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, of);
            SelectObject(mem, ob);
            DeleteObject(bm);
            DeleteDC(mem);
            EndPaint(h_, &ps);
            return 0;
        }
        case WM_SETCURSOR: {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(h_, &p);
            SetCursor(LoadCursorW(nullptr, drag_ || edgeNear(p.x) ? IDC_SIZEWE : IDC_CROSS));
            return TRUE;
        }
        case WM_LBUTTONDOWN: {
            if (span_ <= 0) return 0;
            const int x = GET_X_LPARAM(l);
            if ((drag_ = edgeNear(x)) != 0) { SetCapture(h_); return 0; }
            // Centre the passband on the click, with the dial on a 100 Hz step
            const double mid = (t_.lo + t_.hi) / 2000.0;
            PanTuning t = t_;
            t.khz = std::round((khzAt(x) + (t.lsb ? mid : -mid)) * 10) / 10;
            if (t.khz > 0 && onTune) onTune(t);
            return 0;
        }
        case WM_MOUSEMOVE:
            if (drag_) {
                const int hz = (int)std::lround((khzAt(GET_X_LPARAM(l)) - t_.khz) * (t_.lsb ? -100 : 100)) * 10;
                const bool high = (drag_ == 2) != t_.lsb;  // which audio edge this screen edge is
                if (high) t_.hi = std::clamp(hz, t_.lo + 100, 6000);
                else t_.lo = std::clamp(hz, 0, t_.hi - 100);
                InvalidateRect(h_, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP: ReleaseCapture(); return 0;
        case WM_CAPTURECHANGED:
            if (drag_) { drag_ = 0; if (onTune) onTune(t_); }
            return 0;
        case WM_MOUSEWHEEL:
            wheel_ += GET_WHEEL_DELTA_WPARAM(w);
            for (; std::abs(wheel_) >= WHEEL_DELTA; wheel_ -= wheel_ > 0 ? WHEEL_DELTA : -WHEEL_DELTA)
                if (onZoom) onZoom(wheel_ > 0 ? 1 : -1);
            return 0;
    }
    return DefWindowProcW(h_, m, w, l);
}
