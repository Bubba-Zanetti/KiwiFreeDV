// Spectrum and waterfall view. Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include "kiwi_client.h"

struct PanTuning { double khz = 7177; bool lsb = false; int lo = 50, hi = 3000; };

// All calls and callbacks are on the window's thread.
class Panadapter {
public:
    HWND create(HWND parent, HINSTANCE inst, HFONT font, int x, int y, int w, int h);
    void addRow(WaterfallRow row);
    // Which part of the received span to show; the Kiwi itself only zooms so far.
    void setView(double centreKhz, double spanKhz) { wantCentre_ = centreKhz; wantSpan_ = spanKhz; }
    void clear(const std::wstring& message);
    void setTuning(const PanTuning& t);
    std::function<void(PanTuning)> onTune;  // click or finished drag
    std::function<void(int)> onZoom;        // +1 in, -1 out
private:
    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    void paint(HDC dc, int w, int h);
    void edges(double& a, double& b) const;
    double khzAt(int x) const;
    int xAt(double khz) const;
    int edgeNear(int x) const;
    HWND h_ = nullptr;
    HFONT font_ = nullptr;
    PanTuning t_;
    std::vector<WaterfallRow> rows_;  // newest last
    std::vector<float> avg_;
    std::wstring msg_;
    double start_ = 0, span_ = 0;      // what is on screen
    double avgStart_ = 0, avgSpan_ = 0;  // what avg_ covers
    double wantCentre_ = 0, wantSpan_ = 0;
    float floor_ = -110;
    int px_ = 1;  // line thickness for the screen's scaling
    int drag_ = 0, width_ = 1, wheel_ = 0;  // drag_: 0 none, 1 lower edge, 2 upper edge
};
