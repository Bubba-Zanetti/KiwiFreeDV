// KiwiSDR FreeDV: plays a KiwiSDR's audio into a Windows sound device (such as a
// VoiceMeeter input) so the standalone FreeDV app can decode it. GPL-2.0-or-later.
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <thread>
#include "audio.h"
#include "kiwi_client.h"
#include "kiwi_list.h"
#include "panadapter.h"
#include "rade_decoder.h"
#include "recording.h"
#include "rig.h"
#include "theme.h"

namespace {
constexpr wchar_t kApp[] = L"KiwiSDR FreeDV";
enum : UINT { WM_KIWI_STATUS = WM_APP + 1, WM_KIWI_CLOSED, WM_AUDIO_FAIL, WM_LIST_DONE, WM_PAN_READY, WM_PAN_CLOSED, WM_PAN_ROW, WM_TEST_DONE, WM_PLAY_END, WM_RIG_STATE, WM_RIG_STATUS };
enum Id {
    ADDR = 100, LISTBTN, BROWSER, PW, TLPW, IDENT, FREQ, MODE, LOW, HIGH, TUNE, AGC, MGAIN, DEVICE, REFRESH,
    BUFFER, GAIN, GAINLBL, CONNECT, DISCONNECT, AUTORE, STATUS, SMETER, SMETERLBL, LEVEL, LEVELLBL, INFO, LOG, OUTMODE, RADEINFO, BANDWIDTH, PANON, ZOOMIN, ZOOMOUT, PANCENTRE, SPANLBL, ANALOG, TESTSOUND, ONTOP, AUTOFREQ, FREQADJ, SYNCBIG, SNRBIG,
    RECORD, PLAYREC, RECDIR, RECINFO, SPEECH, SPEECHLBL, ABOUT, PROJECT, SETUP, RIGINFO,
    L_SEARCH = 200, L_LOC, L_FREE, L_RELOAD, L_VIEW, L_STATUS, L_USE, L_SORT,
    R_KIND = 230, R_ADDR, R_MODEL, R_PORT, R_BAUD, R_SYNC, R_SIDE, R_START, R_STATUS, R_CONNECT, R_DISCONNECT
};
constexpr UINT_PTR T_POLL = 1, T_RECONNECT = 2, T_START_AUDIO = 3, T_RIG = 4;

HINSTANCE g_inst;
HFONT g_font;
int g_dpi = 96;
HWND g_main, g_list, g_about, g_setup;
std::wstring g_ini;

std::shared_ptr<KiwiClient> g_client;
std::shared_ptr<KiwiClient> g_wf;  // waterfall stream, or null
bool g_audioStarted = false;
Panadapter g_pan;
constexpr int kZoomMax = 13;  // 3.7 kHz across; beyond the Kiwi's own limit we magnify
int g_zoom = 12;
double g_viewKhz = 0;
std::shared_ptr<Pipeline> g_pipe;
std::shared_ptr<RadeDecoder> g_rade;  // null when passing audio through
std::unique_ptr<AudioOutput> g_out;
std::unique_ptr<WavPlayer> g_player;  // set while a recording plays in place of a receiver
std::wstring g_playing;               // its file name
Recorder g_rec;

// Where the Kiwi's audio goes. The UI can change it while the stream is running.
struct Route {
    explicit Route(std::shared_ptr<Pipeline> p) : pipe(std::move(p)) {}
    void setRade(std::shared_ptr<RadeDecoder> r) { std::lock_guard l(m); rade = std::move(r); }
    void feed(const float* x, size_t n, double rate) {  // network thread
        std::shared_ptr<RadeDecoder> d;
        { std::lock_guard l(m); d = rade; }
        const std::vector<float>* speech = d ? &d->process(x, n, rate) : nullptr;  // keeps decoding during analog listen
        if (speech && !analog) { pipe->feed(speech->data(), speech->size(), RadeDecoder::kSpeechRate); return; }
        std::vector<float> y(x, x + n);
        level.process(y, rate);
        pipe->feed(y.data(), y.size(), rate);
    }
    std::atomic<bool> analog{false};
private:
    std::shared_ptr<Pipeline> pipe;
    std::mutex m;
    std::shared_ptr<RadeDecoder> rade;
    SlowLeveler level{0.1};  // about -20 dBFS
};
std::shared_ptr<Route> g_route;
// The numbers are saved in the settings; kOutMenu is the order they are offered in.
enum { OUT_V2 = 0, OUT_PASS = 1, OUT_V1 = 2 };
constexpr int kOutMenu[] = {OUT_V2, OUT_V1, OUT_PASS};
int g_outMode = OUT_V2;
int outMenuIndex() { return int(std::find(std::begin(kOutMenu), std::end(kOutMenu), g_outMode) - std::begin(kOutMenu)); }
int radeVersion() { return g_outMode == OUT_V2 ? 2 : g_outMode == OUT_V1 ? 1 : 0; }  // 0: not decoding here
std::vector<OutputDevice> g_devs;
WPARAM g_session = 0;  // messages from earlier sessions are ignored
KiwiAddress g_target;
std::wstring g_targetDev, g_targetDevName;
int g_targetRade = 2;  // as radeVersion()
int g_attempts = 0;
ULONGLONG g_startedAt = 0;

int S(int v) { return MulDiv(v, g_dpi, 96); }
HWND item(int id) { return GetDlgItem(g_main, id); }
std::wstring textOf(HWND h) {
    std::wstring s(GetWindowTextLengthW(h) + 1, 0);
    s.resize(GetWindowTextW(h, s.data(), (int)s.size()));
    return s;
}
std::wstring text(int id) { return textOf(item(id)); }
void setText(int id, const std::wstring& s) {
    if (text(id) != s) SetWindowTextW(item(id), s.c_str());  // avoids flicker
}
void setLook(int id, const std::wstring& s, COLORREF c) { setText(id, s); theme::setColor(item(id), c); }
bool checked(int id) { return SendMessageW(item(id), BM_GETCHECK, 0, 0) == BST_CHECKED; }
void error(const std::wstring& m) { MessageBoxW(g_main, m.c_str(), kApp, MB_ICONERROR); }
template <class... A> std::wstring fmt(const wchar_t* f, A... a) {
    wchar_t b[512];
    _snwprintf_s(b, _TRUNCATE, f, a...);
    return b;
}

void log(const std::wstring& s) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    HWND h = item(LOG);
    if (GetWindowTextLengthW(h) > 25000) {
        SendMessageW(h, EM_SETSEL, 0, 12000);
        SendMessageW(h, EM_REPLACESEL, FALSE, (LPARAM)L"");
    }
    int n = GetWindowTextLengthW(h);
    SendMessageW(h, EM_SETSEL, n, n);
    SendMessageW(h, EM_REPLACESEL, FALSE, (LPARAM)(fmt(L"%02d:%02d:%02d  ", t.wHour, t.wMinute, t.wSecond) + s + L"\r\n").c_str());
}

struct Preset { const wchar_t* name; int lo, hi; };
// The RADE V2 widths match ArcturusSDR's RAD2U/RAD2L choices, centred on the signal at 1500 Hz.
const Preset kBandwidths[] = {{L"RADE V2 1.1 kHz (950-2050)", 950, 2050}, {L"RADE V2 1.2 kHz (900-2100)", 900, 2100}, {L"RADE V2 1.3 kHz (850-2150)", 850, 2150}, {L"RADE V2 1.4 kHz (800-2200)", 800, 2200}, {L"RADE V2 1.5 kHz (750-2250)", 750, 2250}, {L"RADE V2 1.6 kHz (700-2300)", 700, 2300}, {L"RADE V2 1.8 kHz (600-2400)", 600, 2400}, {L"RADE V2 2 kHz (500-2500)", 500, 2500},
    {L"Medium (300-2700)", 300, 2700}, {L"Wide (50-3000)", 50, 3000}};
constexpr int kPresets = (int)std::size(kBandwidths);  // "Custom" follows them in the menu

// ---- settings: %APPDATA%\KiwiFreeDV\settings.ini
struct Setting { int id; const wchar_t *key, *def; };
const Setting kText[] = {
    {ADDR, L"address", L""}, {PW, L"password", L""}, {TLPW, L"tlimit_password", L""}, {IDENT, L"ident", L"FreeDV monitor"},
    {FREQ, L"freq_khz", L"7177.000"}, {LOW, L"low_hz", L"300"}, {HIGH, L"high_hz", L"2700"}, {MGAIN, L"manual_gain", L"50"}};

std::wstring getIni(const wchar_t* k, const wchar_t* def) {
    wchar_t b[1024];
    GetPrivateProfileStringW(L"app", k, def, b, 1024, g_ini.c_str());
    return b;
}
void putIni(const wchar_t* k, const std::wstring& v) {
    WritePrivateProfileStringW(L"app", k, (L"\"" + v + L"\"").c_str(), g_ini.c_str());
}
// "/settings C:\folder\file.ini" at the end of the command line uses that file instead, for testing.
void initIni(const wchar_t* cmd) {
    if (const wchar_t* s = wcsstr(cmd, L"/settings ")) { g_ini = s + 10; return; }
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p))) g_ini = p;
    CoTaskMemFree(p);
    g_ini += L"\\KiwiFreeDV";
    CreateDirectoryW(g_ini.c_str(), nullptr);
    g_ini += L"\\settings.ini";
    // A UTF-16 marker makes Windows keep non-English text in the file.
    HANDLE h = CreateFileW(g_ini.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) { DWORD n; WriteFile(h, "\xFF\xFE", 2, &n, nullptr); CloseHandle(h); }
}
int comboSel(int id) { return (int)SendMessageW(item(id), CB_GETCURSEL, 0, 0); }
const wchar_t* deviceKey() { return g_outMode == OUT_PASS ? L"device_id" : L"device_id_decode"; }  // one for listening, one for FreeDV
double gainDb() { return (double)SendMessageW(item(GAIN), TBM_GETPOS, 0, 0); }

void saveSettings() {
    for (auto& s : kText) putIni(s.key, text(s.id));
    putIni(L"mode", text(MODE));
    putIni(L"buffer_ms", text(BUFFER));
    putIni(L"panadapter", checked(PANON) ? L"1" : L"0");
    putIni(L"always_on_top", checked(ONTOP) ? L"1" : L"0");
    putIni(L"auto_frequency", checked(AUTOFREQ) ? L"1" : L"0");
    putIni(L"zoom", std::to_wstring(g_zoom));
    putIni(L"kiwi_agc", checked(AGC) ? L"1" : L"0");
    putIni(L"auto_reconnect", checked(AUTORE) ? L"1" : L"0");
    putIni(L"gain_db", std::to_wstring((int)gainDb()));
    int d = comboSel(DEVICE);
    if (d >= 0) putIni(deviceKey(), g_devs[d].id);
    putIni(L"output_mode", std::to_wstring(g_outMode));
    int n = (int)SendMessageW(item(ADDR), CB_GETCOUNT, 0, 0);
    for (int i = 0; i < 12; ++i) {
        std::wstring v;
        if (i < n) {
            v.resize(SendMessageW(item(ADDR), CB_GETLBTEXTLEN, i, 0) + 1);
            v.resize(SendMessageW(item(ADDR), CB_GETLBTEXT, i, (LPARAM)v.data()));
        }
        putIni((L"recent" + std::to_wstring(i)).c_str(), v);
    }
}

void refreshDevices(bool keep = true) {
    int cur = keep ? comboSel(DEVICE) : -1;
    std::wstring want = cur >= 0 ? g_devs[cur].id : getIni(deviceKey(), L"");
    if (want.empty() && g_outMode != OUT_PASS) want = defaultOutputId();
    try { g_devs = listOutputDevices(); }
    catch (const std::exception& e) { g_devs.clear(); log(widen(e.what())); }
    HWND h = item(DEVICE);
    SendMessageW(h, CB_RESETCONTENT, 0, 0);
    int sel = 0;
    for (size_t i = 0; i < g_devs.size(); ++i) {
        SendMessageW(h, CB_ADDSTRING, 0, (LPARAM)g_devs[i].name.c_str());
        if (g_devs[i].id == want) sel = (int)i;
    }
    SendMessageW(h, CB_SETCURSEL, sel, 0);
}

// ---- tuning
struct Tuning { double khz; std::string mode; int lo, hi; };
Tuning g_tuned{};  // what the Kiwi was last told, as the boxes may be half edited
// How far off the last decoded signal was, kept on screen after it ends.
struct { bool valid = false; float hz = 0; int ticks = 0; bool logged = false; float loggedHz = 0; } g_adj;
void splitRecording();
void noteTuned(const Tuning& t) {
    const bool moved = t.khz != g_tuned.khz || t.mode != g_tuned.mode;
    if (moved) {
        g_adj = {};
        if (g_rade) g_rade->restart = true;
    }
    g_tuned = t;
    if (moved) splitRecording();
}

// ---- recording
std::wstring recordingsDir() {
    PWSTR p = nullptr;
    std::wstring d;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &p))) d = p;
    CoTaskMemFree(p);
    d += L"\\KiwiFreeDV recordings";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}
std::wstring fileName(const std::wstring& path) { return path.substr(path.find_last_of(L"\\/") + 1); }
std::wstring clock(double s) { return fmt(L"%d:%02d", (int)s / 60, (int)s % 60); }
void beginRecording() {
    std::wstring path = recordingsDir() + L"\\" + recordingName({g_tuned.khz, g_tuned.mode == "lsb", radeVersion()});
    const std::wstring stem = path.substr(0, path.size() - 4);
    for (int i = 2; GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; ++i) path = stem + fmt(L" (%d).wav", i);
    g_rec.start(path);
}
void endRecording() {
    const double s = g_rec.seconds();
    const std::wstring p = g_rec.stop();
    SendMessageW(item(RECORD), BM_SETCHECK, BST_UNCHECKED, 0);
    if (!p.empty()) log(L"Recorded " + clock(s) + L": " + fileName(p));
}
void splitRecording() {  // so each file's name is true for all of it
    if (!g_rec.active()) return;
    endRecording();
    beginRecording();
    SendMessageW(item(RECORD), BM_SETCHECK, BST_CHECKED, 0);
}
void toggleRecording() {
    if (!checked(RECORD)) { endRecording(); return; }
    beginRecording();
    log(L"Recording the received signal.");
}
// In LSB the audio is upside down, so a high pitch means a low radio frequency.
std::wstring adjustment(float audioHz) {
    const float rf = g_tuned.mode == "lsb" ? -audioHz : audioHz;
    const int n = std::abs((int)std::lround(rf));
    if (n <= 2) return L"on frequency, no adjustment needed";
    if (g_tuned.khz <= 0) return fmt(L"move your transmitter %s %d Hz", rf > 0 ? L"DOWN" : L"UP", n);  // a recording that doesn't say
    return fmt(L"move your transmitter %s %d Hz (%.1f ppm)", rf > 0 ? L"DOWN" : L"UP", n, n * 1000 / g_tuned.khz);
}
bool readTuning(Tuning& t, bool quiet = false) {
    t.khz = _wtof(text(FREQ).c_str());
    t.lo = _wtoi(text(LOW).c_str());
    t.hi = _wtoi(text(HIGH).c_str());
    t.mode = comboSel(MODE) == 1 ? "lsb" : "usb";
    if (quiet && !(t.khz > 0 && t.khz <= 32000 && 0 <= t.lo && t.lo < t.hi && t.hi <= 6000)) return false;
    if (!(t.khz > 0 && t.khz <= 32000)) { error(L"Frequency must be in kHz, between 0 and 32000."); return false; }
    if (!(0 <= t.lo && t.lo < t.hi && t.hi <= 6000)) {
        error(L"Passband must be like 50 to 3000 Hz (low below high, at most 6000).");
        return false;
    }
    return true;
}
void syncBandwidth() {  // shows which preset, if any, matches the passband boxes
    int lo = _wtoi(text(LOW).c_str()), hi = _wtoi(text(HIGH).c_str()), sel = kPresets;
    for (int i = 0; i < kPresets; ++i) if (kBandwidths[i].lo == lo && kBandwidths[i].hi == hi) sel = i;
    SendMessageW(item(BANDWIDTH), CB_SETCURSEL, sel, 0);
}
double passCentre(const Tuning& t) { return t.khz + (t.mode == "lsb" ? -1 : 1) * (t.lo + t.hi) / 2000.0; }
void setView(double khz) {
    g_viewKhz = khz;
    if (g_wf) g_wf->setView(g_zoom, khz);
    double span = 30000.0 / (1 << g_zoom);
    g_pan.setView(khz, span);
    setText(SPANLBL, fmt(span < 100 ? L"Span %.1f kHz" : L"Span %.0f kHz", span));
}
void showTuning(const Tuning& t) {
    g_pan.setTuning({t.khz, t.mode == "lsb", t.lo, t.hi});
    if (std::abs(passCentre(t) - g_viewKhz) > 0.45 * 30000 / (1 << g_zoom)) setView(passCentre(t));  // keep it in view
}
void zoomBy(int d) {
    int z = std::clamp(g_zoom + d, 0, kZoomMax);
    Tuning t{_wtof(text(FREQ).c_str()), comboSel(MODE) == 1 ? "lsb" : "usb", _wtoi(text(LOW).c_str()), _wtoi(text(HIGH).c_str())};
    if (d && z == g_zoom) return;
    g_zoom = z;
    setView(passCentre(t));
}
// ---- the rig
enum { RIG_OFF = 0, RIG_CAT = 1, RIG_TCI = 2 };                  // saved in the settings
enum { SYNC_FROM_RIG = 0, SYNC_TO_RIG = 1, SYNC_BOTH = 2 };  // likewise
std::shared_ptr<RigLink> g_rig;
WPARAM g_rigSession = 0;  // messages from earlier links are ignored
RigLink::State g_rigNow;
bool g_rigLinked = false;
std::wstring g_rigText;   // what Setup shows
int rigSync() { return std::clamp(_wtoi(getIni(L"rig_sync", L"0").c_str()), 0, 2); }
bool rigSideband() { return getIni(L"rig_sideband", L"1") == L"1"; }
void showRig() {
    std::wstring s;
    if (g_rigLinked && g_rigNow.hz) s = fmt(L"Rig: %.3f kHz %s", g_rigNow.hz / 1000.0, widen(g_rigNow.mode).c_str());
    else if (g_rig) s = L"Rig: not connected";
    setText(RIGINFO, s);
    theme::setColor(item(RIGINFO), g_rigLinked ? theme::kGood : theme::kWarn);
    if (!g_setup) return;
    SetWindowTextW(GetDlgItem(g_setup, R_STATUS), g_rigText.c_str());
    theme::setColor(GetDlgItem(g_setup, R_STATUS), g_rigLinked ? theme::kGood : g_rig ? theme::kWarn : theme::kDim);
    EnableWindow(GetDlgItem(g_setup, R_DISCONNECT), g_rig != nullptr);
}
void tuneRig() {  // sends the app's frequency to the rig, if Setup says to
    Tuning t;
    if (!g_rigLinked || rigSync() == SYNC_FROM_RIG || !readTuning(t, true)) return;
    const int now = sidebandOf(g_rigNow.mode);
    g_rig->tune(std::llround(t.khz * 1000), rigSideband() || now < 0 ? t.mode == "lsb" : now);
}
void applyTuning(bool fromRig = false) {
    Tuning t;
    if (!readTuning(t, fromRig)) return;
    showTuning(t);
    if (!fromRig) tuneRig();
    if (!g_client) return;
    noteTuned(t);
    g_client->tune(t.khz, t.mode, t.lo, t.hi);
    log(fmt(L"Tuned to %.3f kHz %s, %d to %d Hz%s", t.khz, t.mode == "lsb" ? L"LSB" : L"USB", t.lo, t.hi, fromRig ? L", following the rig" : L""));
}
void followRig() {
    if (!g_rigLinked || !g_rigNow.hz || rigSync() == SYNC_TO_RIG) return;
    const double khz = g_rigNow.hz / 1000.0;
    if (khz > 32000) return;  // beyond any Kiwi
    const int side = rigSideband() ? sidebandOf(g_rigNow.mode) : -1;
    const std::wstring f = fmt(L"%.3f", khz);
    if (text(FREQ) == f && (side < 0 || side == comboSel(MODE))) return;
    setText(FREQ, f);
    if (side >= 0) SendMessageW(item(MODE), CB_SETCURSEL, side, 0);
    applyTuning(true);
}
void stopRig() {
    ++g_rigSession;
    KillTimer(g_main, T_RIG);
    if (g_rig) g_rig->stop();
    g_rig.reset();
    g_rigLinked = false;
    g_rigNow = {};
    g_rigText = L"Not connected.";
    showRig();
}
void startRig() {
    stopRig();
    const int kind = _wtoi(getIni(L"rig_kind", L"0").c_str());
    if (kind != RIG_CAT && kind != RIG_TCI) return;
    RigLink::Config c;
    c.tci = kind == RIG_TCI;
    c.address = narrow(c.tci ? getIni(L"tci_address", L"localhost:50001") : getIni(L"cat_port", L""));
    c.model = (unsigned)_wtoi(getIni(L"cat_model", L"0").c_str());
    c.baud = _wtoi(getIni(L"cat_speed", L"0").c_str());
    if (!c.tci && (!c.model || c.address.empty())) { g_rigText = L"Choose the rig and its port."; showRig(); return; }
    const WPARAM s = g_rigSession;
    g_rig = std::make_shared<RigLink>(c);
    g_rig->onState = [s](RigLink::State st) {
        auto* p = new RigLink::State(std::move(st));
        if (!PostMessageW(g_main, WM_RIG_STATE, s, (LPARAM)p)) delete p;
    };
    g_rig->onStatus = [s](bool ok, std::string why) {
        auto* p = new std::wstring((ok ? L"+" : L"-") + widen(why));
        if (!PostMessageW(g_main, WM_RIG_STATUS, s, (LPARAM)p)) delete p;
    };
    g_rigText = L"Connecting ...";
    showRig();
    g_rig->start();
}
void applyAgc() { if (g_client) g_client->setAgc(checked(AGC), _wtoi(text(MGAIN).c_str())); }
void applyGain() {
    InvalidateRect(item(GAIN), nullptr, TRUE);
    setText(GAINLBL, fmt(L"%+.0f dB", gainDb()));
    if (g_pipe) g_pipe->setGainDb(gainDb());
}

// ---- session
bool active() { return g_client || g_player; }
bool hearing() { return g_player || (g_client && g_client->sampleRate > 0); }  // audio is arriving
void stopSession() {
    ++g_session;
    g_player.reset();
    KillTimer(g_main, T_START_AUDIO);
    if (g_wf) g_wf->stop();
    g_wf.reset();
    g_audioStarted = false;
    g_pan.clear(L"The panadapter appears here when connected");
    if (g_client) g_client->stop();
    g_client.reset();
    g_out.reset();
    g_pipe.reset();
    g_rade.reset();
    g_route.reset();
}
void setIdle(const std::wstring& status) {
    KillTimer(g_main, T_RECONNECT);
    stopSession();
    if (checked(RECORD)) endRecording();  // it carries on through automatic reconnections, but not past this
    EnableWindow(item(RECORD), FALSE);
    setText(STATUS, status);
    EnableWindow(item(CONNECT), TRUE);
    EnableWindow(item(DISCONNECT), FALSE);
}
void post(UINT m, WPARAM s, const std::string& t) {
    auto* p = new std::wstring(widen(t));
    if (!PostMessageW(g_main, m, s, (LPARAM)p)) delete p;
}
// Opens the chosen device, and the decoder if needed, for the current session. False if it had to stop.
bool openOutput() {
    const WPARAM s = g_session;
    g_out.reset();
    try {
        if (!g_targetRade) g_rade.reset();
        else if (!g_rade || g_rade->version != g_targetRade) {
            g_rade = std::make_shared<RadeDecoder>(g_targetRade);
            g_rade->autoFreq = checked(AUTOFREQ);
            g_adj = {};
        }
        g_route->setRade(g_rade);
        g_route->analog = checked(ANALOG);
        g_out = std::make_unique<AudioOutput>(g_pipe, g_targetDev, [s](std::string e) { post(WM_AUDIO_FAIL, s, e); });
    } catch (const std::exception& e) {
        setIdle(L"Not connected");
        error(L"Couldn't start audio on " + g_targetDevName + L":\n" + widen(e.what()));
        return false;
    }
    log((g_targetRade ? fmt(L"Decoding RADE V%d, speech to: ", g_targetRade) : std::wstring(L"Received audio to: ")) + g_targetDevName);
    return true;
}
bool readDevice() {
    int d = comboSel(DEVICE);
    if (d < 0) return false;
    g_targetDev = g_devs[d].id;
    g_targetDevName = g_devs[d].name;
    g_targetRade = radeVersion();
    return true;
}
void changeDevice() {  // applies at once, also between reconnect attempts
    saveSettings();
    if (readDevice() && active()) openOutput();
}
void showOutputMode() {
    EnableWindow(item(ANALOG), g_outMode != OUT_PASS);  // passing audio on already gives the raw signal
    EnableWindow(item(AUTOFREQ), g_outMode == OUT_V2);  // V1 copes with about 50 Hz without it
}
void changeOutputMode() {
    const int n = comboSel(OUTMODE);
    if (n < 0 || kOutMenu[n] == g_outMode) return;
    saveSettings();  // remembers the device chosen for the old mode
    g_outMode = kOutMenu[n];
    showOutputMode();
    refreshDevices(false);
    changeDevice();
    splitRecording();
}
void changeAnalog() {
    if (g_route) g_route->analog = checked(ANALOG);
    if (active()) log(checked(ANALOG) ? L"Analog listen on: you hear the raw signal." : L"Analog listen off: you hear decoded speech.");
}
void changeAutoFreq() {
    if (g_rade) g_rade->autoFreq = checked(AUTOFREQ);
    if (active()) log(checked(AUTOFREQ) ? L"Auto frequency adjust on." : L"Auto frequency adjust off: only signals within about 31 Hz will decode.");
}
void setOnTop() {
    SetWindowPos(g_main, checked(ONTOP) ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}
void testSound() {
    int d = comboSel(DEVICE);
    if (d < 0) return;
    EnableWindow(item(TESTSOUND), FALSE);
    log(L"Test sound to: " + g_devs[d].name);
    std::thread([h = g_main, id = g_devs[d].id, db = gainDb()] {
        auto* err = new std::wstring;
        try {
            auto p = std::make_shared<Pipeline>(AudioOutput::kRate, 100, db);
            AudioOutput out(p, id, [](std::string) {});
            std::vector<float> x(480);
            for (int k = 0, n = 0; k < 100; ++k) {  // 1 s: two notes, faded at the ends
                for (float& v : x) {
                    const double t = n++ / 48000.0, f = t < 0.5 ? 660 : 880, env = std::min({1.0, t * 50, (1 - t) * 50});
                    v = float(0.1 * env * std::sin(2 * std::numbers::pi * f * t));
                }
                p->feed(x.data(), x.size(), 48000);
                Sleep(k < 20 ? 0 : 10);
            }
            Sleep(500);
        } catch (const std::exception& e) { *err = widen(e.what()); }
        if (!PostMessageW(h, WM_TEST_DONE, 0, (LPARAM)err)) delete err;
    }).detach();
}
void startAudio() {
    KillTimer(g_main, T_START_AUDIO);
    if (g_client && !g_audioStarted) { g_audioStarted = true; g_client->start(); }
}
void startSession(bool withPan = true) {
    stopSession();
    Tuning t;
    if (!readTuning(t)) { setIdle(L"Not connected"); return; }
    const WPARAM s = g_session;
    auto pipe = std::make_shared<Pipeline>(AudioOutput::kRate, _wtoi(text(BUFFER).c_str()), gainDb());
    auto route = std::make_shared<Route>(pipe);
    g_pipe = pipe;
    g_route = route;
    if (!openOutput()) return;
    KiwiClient::Config c;
    c.addr = g_target;
    c.timestamp = (long long)(GetTickCount64() ^ (GetTickCount64() << 13)) & 0x7FFFFFFF;  // links audio and waterfall
    if (!c.timestamp) c.timestamp = 1;
    c.password = narrow(text(PW));
    c.tlimitPassword = narrow(text(TLPW));
    if (auto id = narrow(text(IDENT)); !id.empty()) c.ident = id;
    g_client = std::make_shared<KiwiClient>(c);
    g_client->onAudio = [route](const float* x, size_t n, double r) { g_rec.feed(x, n, r); route->feed(x, n, r); };
    g_client->onStatus = [s](std::string m) { post(WM_KIWI_STATUS, s, m); };
    g_client->onClosed = [s](KiwiEnd e, std::string m) { post(WM_KIWI_CLOSED, s, (e == KiwiEnd::Network ? "R" : e == KiwiEnd::Silent ? "Q" : "S") + m); };
    noteTuned(t);
    g_client->tune(t.khz, t.mode, t.lo, t.hi);
    applyAgc();
    g_startedAt = GetTickCount64();
    showTuning(t);
    if (withPan && checked(PANON)) {
        // Waterfall first: a Kiwi with fewer waterfalls than channels then gives us a channel that has one.
        c.waterfall = true;
        g_wf = std::make_shared<KiwiClient>(c);
        g_wf->onStatus = [](std::string) {};
        g_wf->onReady = [s] { PostMessageW(g_main, WM_PAN_READY, s, 0); };
        g_wf->onClosed = [s](KiwiEnd, std::string m) { post(WM_PAN_CLOSED, s, m); };
        g_wf->onWaterfall = [s](WaterfallRow r) {
            auto* p = new WaterfallRow(std::move(r));
            if (!PostMessageW(g_main, WM_PAN_ROW, s, (LPARAM)p)) delete p;
        };
        setView(passCentre(t));
        g_pan.clear(L"Connecting ...");
        setText(STATUS, L"Connecting ...");
        g_wf->start();
        SetTimer(g_main, T_START_AUDIO, 5000, nullptr);  // audio goes ahead even if the waterfall is slow
    } else {
        g_pan.clear(withPan ? L"The panadapter is switched off" : L"No panadapter: this Kiwi has only one free app slot");
        startAudio();
    }
    EnableWindow(item(CONNECT), FALSE);
    EnableWindow(item(DISCONNECT), TRUE);
    EnableWindow(item(RECORD), TRUE);
}
// Puts a recording through the same path as a receiver's audio: decoded here, or sent on to FreeDV.
void playRecording(const std::wstring& path) {
    WavAudio a;
    try { a = readWav(path); }
    catch (const std::exception& e) { error(fileName(path) + L"\n\n" + widen(e.what())); return; }
    if (!readDevice()) { error(L"Pick an output device first."); return; }
    setIdle(L"Not connected");
    const RecordingInfo r = parseRecordingName(path);
    g_adj = {};
    g_tuned = {r.khz, r.khz > 0 ? (r.lsb ? "lsb" : "usb") : (comboSel(MODE) == 1 ? "lsb" : "usb"), 0, 0};
    const WPARAM s = g_session;
    g_pipe = std::make_shared<Pipeline>(AudioOutput::kRate, _wtoi(text(BUFFER).c_str()), gainDb());
    auto route = std::make_shared<Route>(g_pipe);
    g_route = route;
    if (!openOutput()) return;
    g_playing = fileName(path);
    log(L"Playing " + clock(a.seconds()) + L": " + g_playing);
    if (r.rade && g_targetRade && r.rade != g_targetRade)
        log(fmt(L"This was recorded as RADE V%d. If it doesn't decode, change Output to RADE V%d.", r.rade, r.rade));
    g_player = std::make_unique<WavPlayer>(std::move(a), [route](const float* x, size_t n, double rate) { route->feed(x, n, rate); },
                                           [s] { PostMessageW(g_main, WM_PLAY_END, s, 0); });
    g_pan.clear(L"Playing a recording: there is no panadapter");
    EnableWindow(item(CONNECT), FALSE);
    EnableWindow(item(DISCONNECT), TRUE);
}
void chooseRecording() {
    wchar_t f[1024] = L"";
    const std::wstring dir = recordingsDir();
    OPENFILENAMEW o{sizeof o};
    o.hwndOwner = g_main;
    o.lpstrFilter = L"Recordings (*.wav)\0*.wav\0";
    o.lpstrFile = f;
    o.nMaxFile = (DWORD)std::size(f);
    o.lpstrInitialDir = dir.c_str();
    o.lpstrTitle = L"Play a recording through the decoder";
    o.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (GetOpenFileNameW(&o)) playRecording(f);
}
void connect() {
    std::wstring a = text(ADDR);
    try { g_target = parseKiwiAddress(narrow(a)); }
    catch (const std::exception& e) { error(widen(e.what())); return; }
    if (g_target.freqKhz) setText(FREQ, fmt(L"%.3f", *g_target.freqKhz));
    if (!g_target.mode.empty()) SendMessageW(item(MODE), CB_SETCURSEL, g_target.mode == "lsb" ? 1 : 0, 0);
    if (!readDevice()) { error(L"Pick an output device first."); return; }
    HWND h = item(ADDR);
    int old = (int)SendMessageW(h, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)a.c_str());
    if (old >= 0) SendMessageW(h, CB_DELETESTRING, old, 0);
    SendMessageW(h, CB_INSERTSTRING, 0, (LPARAM)a.c_str());
    SendMessageW(h, CB_SETCURSEL, 0, 0);
    saveSettings();
    g_attempts = 0;
    g_adj = {};
    startSession();
    tuneRig();
}
void onClosed(const std::wstring& tagged) {
    std::wstring msg = tagged.substr(1);
    if (tagged[0] == L'Q' && g_wf) {  // the waterfall may have taken the only app slot
        log(L"No answer for audio; trying once more without the panadapter.");
        startSession(false);
        return;
    }
    log(msg);
    if (g_player) { setIdle(L"Stopped: " + msg); return; }
    if (GetTickCount64() - g_startedAt > 120000) g_attempts = 0;
    if (tagged[0] == L'R' && checked(AUTORE) && g_attempts < 8) {
        int delay = std::min(60, 5 << g_attempts++);
        stopSession();
        setText(STATUS, fmt(L"Connection dropped. Reconnecting in %d s (try %d of 8) ...", delay, g_attempts));
        SetTimer(g_main, T_RECONNECT, delay * 1000, nullptr);
    } else setIdle(L"Stopped: " + msg);
}
void openBrowser() {
    Tuning t;
    try {
        KiwiAddress a = parseKiwiAddress(narrow(text(ADDR)));
        if (!readTuning(t)) return;
        std::wstring u = fmt(L"%s://%s:%d/?f=%.2f%s", a.secure ? L"https" : L"http", widen(a.host).c_str(), a.port, t.khz, widen(t.mode).c_str());
        ShellExecuteW(g_main, L"open", u.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } catch (const std::exception& e) { error(widen(e.what())); }
}
void pollRecording() {
    if (g_player) setText(STATUS, L"Playing " + clock(g_player->position()) + L" of " + clock(g_player->length()) + L": " + g_playing);
    if (checked(RECORD) && !g_rec.active()) {
        const std::string e = g_rec.error();
        endRecording();
        log(L"Recording stopped: " + widen(e));
        error(L"Recording stopped: " + widen(e) + L".");
    }
    setText(RECINFO, g_rec.active() ? L"Recording " + clock(g_rec.seconds()) : L"");
}
// The decoded speech is as loud as the sender's microphone made it, however strong the signal is.
// FreeDV's transmit AGC aims for -26 LUFS. Ten voices sent at that level read -24 to -28 here, in V1 and V2.
constexpr float kSpeechLow = -32, kSpeechHigh = -20;
void pollSpeech() {
    const bool on = g_rade && hearing(), ready = on && g_rade->speech.talking >= 100;  // 1 s of talking
    const float a = on ? g_rade->speech.averageDb.load() : 0.f;
    const COLORREF c = !ready ? theme::kDim : a < kSpeechLow ? theme::kWarn : a > kSpeechHigh ? theme::kBad : theme::kGood;
    SendMessageW(item(SPEECH), PBM_SETPOS, on && g_rade->sync ? (WPARAM)std::clamp((g_rade->speech.nowDb + 60) / 0.6f, 0.f, 100.f) : 0, 0);
    theme::setColor(item(SPEECH), ready ? c : theme::kAccent);
    setLook(SPEECHLBL, ready ? fmt(L"%s%s  average %.0f, peak %.0f dBFS", g_rade->sync ? L"" : L"Last: ", a < kSpeechLow ? L"LOW" : a > kSpeechHigh ? L"HIGH" : L"GOOD",
                                   a, g_rade->speech.peakDb.load())
                       : on && g_rade->sync ? std::wstring(L"measuring ...") : L"", c);
}
void poll() {
    pollRecording();
    float r = g_client ? g_client->rssi.load() : -999.f;
    if (r > -900) {
        int s = std::max(0, (int)std::lround(9 + (r + 73) / 6));
        std::wstring su = r <= -73 ? fmt(L"S%d", s) : fmt(L"S9+%d", (int)std::lround(r + 73));
        SendMessageW(item(SMETER), PBM_SETPOS, (WPARAM)std::clamp((r + 127) / 0.8f, 0.f, 100.f), 0);
        setText(SMETERLBL, fmt(L"%s  %.0f dBm%s", su.c_str(), r, g_client->adcOverload ? L"  ADC OVERLOAD" : L""));
    } else { SendMessageW(item(SMETER), PBM_SETPOS, 0, 0); setText(SMETERLBL, L""); }
    if (g_rade && hearing()) {
        const std::wstring rn = fmt(L"RADE V%d", g_rade->version);
        const int mt = g_rade->mistune;
        const float off = g_rade->offsetHz;
        if (!g_rade->sync) g_adj.ticks = 0;
        else if (++g_adj.ticks >= 10) {  // about 1.5 s of lock
            g_adj.valid = true;
            g_adj.hz = off;
            if (!g_adj.logged || std::abs(off - g_adj.loggedHz) > 5) {
                g_adj.logged = true;
                g_adj.loggedHz = off;
                log(rn + L" signal: " + adjustment(off));
            }
        }
        setText(FREQADJ, g_rade->sync ? L"Adjustment: " + (g_adj.ticks >= 10 ? adjustment(off) : std::wstring(L"measuring ..."))
                         : mt ? fmt(L"Adjustment: move your transmitter %s about 50 Hz (rough)", (mt > 0) != (g_tuned.mode == "lsb") ? L"DOWN" : L"UP")
                         : g_adj.valid ? L"Adjustment (last signal): " + adjustment(g_adj.hz)
                                       : L"Adjustment: shown when a " + rn + L" signal is heard");
        setText(RADEINFO, (checked(ANALOG) ? L"ANALOG LISTEN ON.  " : L"") + (g_rade->sync ? rn + fmt(L": IN SYNC, SNR %.0f dB%s", g_rade->snrDb.load(), g_rade->shiftHz != 0 ? L", frequency corrected automatically" : L"")
                          : mt ? std::wstring(checked(AUTOFREQ) ? L"RADE V2: signal found but off frequency, correcting ..." : L"RADE V2: signal found but too far off frequency to decode")
                               : (g_rade->shiftHz != 0 ? rn + fmt(L": listening for a signal (auto-tuned %+.0f Hz)", g_rade->shiftHz.load())
                                                               : rn + L": listening for a signal")));
        const bool sure = g_rade->sync && g_adj.ticks >= 10;
        const float shown = g_rade->sync ? off : g_adj.hz;
        theme::setColor(item(FREQADJ), sure || (!g_rade->sync && !mt && g_adj.valid) ? (std::abs(std::lround(shown)) <= 2 ? theme::kGood : theme::kWarn)
                                       : mt && !g_rade->sync ? theme::kWarn : theme::kDim);
        if (g_rade->sync) setLook(SYNCBIG, L"In sync", theme::kGood);
        else if (mt) setLook(SYNCBIG, L"Off frequency", theme::kWarn);
        else setLook(SYNCBIG, L"Listening", theme::kText);
        setText(SNRBIG, g_rade->sync ? fmt(L"SNR %.0f dB", g_rade->snrDb.load()) : L"");
    } else {
        setText(RADEINFO, L"");
        setText(FREQADJ, L"");
        setText(SNRBIG, L"");
        if (hearing()) setLook(SYNCBIG, L"Sending to FreeDV", theme::kGood);
        else setLook(SYNCBIG, g_client ? L"Connecting" : L"Ready to connect", theme::kDim);
    }
    pollSpeech();
    if (g_pipe && hearing()) {
        float p = g_pipe->peakDb;
        SendMessageW(item(LEVEL), PBM_SETPOS, (WPARAM)std::clamp((p + 60) / 0.6f, 0.f, 100.f), 0);
        theme::setColor(item(LEVEL), p > -0.5 ? theme::kBad : theme::kAccent);
        theme::setColor(item(LEVELLBL), p > -0.5 ? theme::kBad : theme::kText);
        setText(LEVELLBL, fmt(L"peak %.0f dBFS%s", p, p > -0.5 ? L"  CLIPPING" : L""));
        setText(INFO, (g_player ? std::wstring(L"Recording") : L"Kiwi " + widen(g_client->version())) + fmt(L", %.3f Hz to %.0f Hz, buffer %.0f ms, clock trim %+.0f ppm, gaps %u",
                          g_player ? (double)g_player->rate() : g_client->sampleRate.load(), g_pipe->outRate(), g_pipe->bufferMs(), g_pipe->driftPpm.load(), g_pipe->gaps.load()));
    } else { SendMessageW(item(LEVEL), PBM_SETPOS, 0, 0); setText(LEVELLBL, L""); }
}

// ---- controls
HWND mk(HWND p, const wchar_t* cls, const wchar_t* t, DWORD st, int x, int y, int w, int h, int id = -1, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, t, WS_CHILD | WS_VISIBLE | st, S(x), S(y), S(w), S(h), p, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    return c;
}
constexpr int kRow = 28;  // height of a box or button
void label(HWND p, const wchar_t* t, int x, int y, int w, int id = -1, HFONT f = nullptr, int h = 18) {
    HWND c = mk(p, L"STATIC", t, SS_NOPREFIX | SS_ENDELLIPSIS, x, y + (kRow - 18) / 2, w, h, id);
    if (f) SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
}
void hint(HWND p, const wchar_t* t, int x, int y, int w) { theme::setColor(mk(p, L"STATIC", t, SS_NOPREFIX | SS_ENDELLIPSIS, x, y + (kRow - 18) / 2, w, 18), theme::kDim); }
void edit(HWND p, int x, int y, int w, int id, DWORD st = 0) {
    HWND h = mk(p, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | st, x, y, w, kRow, id);
    theme::field(p, h, {S(x), S(y), S(x + w), S(y + kRow)});
}
void button(HWND p, const wchar_t* t, int x, int y, int w, int id) { mk(p, L"BUTTON", t, WS_TABSTOP, x, y, w, kRow, id); }
void check(HWND p, const wchar_t* t, int x, int y, int w, int id) { mk(p, L"BUTTON", t, WS_TABSTOP | BS_AUTOCHECKBOX, x, y, w, kRow, id); }
void combo(HWND p, int x, int y, int w, int id, std::initializer_list<const wchar_t*> v, DWORD st = CBS_DROPDOWNLIST) {
    HWND h = mk(p, L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_AUTOHSCROLL | st, x, y, w, 300, id);
    for (auto* s : v) SendMessageW(h, CB_ADDSTRING, 0, (LPARAM)s);
    theme::dressCombo(h, S(kRow));
}
void card(HWND p, const wchar_t* t, int x, int y, int w, int h) { theme::card(p, t, {S(x), S(y), S(x + w), S(y + h)}); }

const struct { int id, left; const wchar_t* text; } kTips[] = {  // left: width of the label beside the control
    {ADDR, 122, L"The KiwiSDR receiver to use. Type its address, paste its web link, or open the list for ones you've used before."},
    {ABOUT, 0, L"What this program is for, and who made it."},
    {SETUP, 0, L"Connect your transceiver by CAT or TCI, so that it and this app stay on the same frequency."},
    {RIGINFO, 0, L"What your transceiver is tuned to. Change the connection in Setup."},
    {LISTBTN, 0, L"Find a public receiver by distance, SNR, users, name or location."},
    {BROWSER, 0, L"Open this receiver, on this frequency, in your web browser."},
    {PW, 122, L"Only for private receivers. Leave it blank for public ones."},
    {TLPW, 130, L"Only if the owner gave you a password to get past their listening time limit."},
    {IDENT, 122, L"The name this receiver shows for you. Your callsign is a courteous choice."},
    {FREQ, 122, L"Your transmitter's dial frequency in kHz, for example 7177.000. Press Enter or Tune to apply it."},
    {MODE, 0, L"The sideband. It must match your transmitter, or nothing decodes."},
    {LOW, 82, L"Lower edge of the audio the receiver passes, in Hz. Press Enter or Tune to apply it."},
    {HIGH, 20, L"Upper edge of the audio the receiver passes, in Hz. Press Enter or Tune to apply it."},
    {TUNE, 0, L"Send the frequency, sideband and passband to the receiver."},
    {BANDWIDTH, 122, L"Ready-made passbands. The RADE V2 ones are centred on the signal. Use a narrower one if there's interference close by."},
    {AGC, 0, L"Let the receiver set its own gain. Normally off, as the app levels the signal itself."},
    {MGAIN, 32, L"The receiver's gain when Kiwi AGC is off. 50 is normal. Lower it if strong signals overload. Press Enter to apply it."},
    {OUTMODE, 122, L"Decode RADE V2 or RADE V1 in this app, or pass the audio to the FreeDV app for other modes. It must match what is being sent."},
    {ANALOG, 0, L"Hear the raw signal instead of decoded speech, to check that the receiver can hear you. Only used when this app does the decoding."},
    {DEVICE, 122, L"Where the sound is played. Choose the headphones or speakers you want to listen on."},
    {REFRESH, 0, L"Look for sound devices again, for example after plugging in headphones."},
    {GAIN, 115, L"Volume of the sound. Start at +0 dB, and lower it if CLIPPING appears."},
    {BUFFER, 64, L"Protection against internet hiccups. Raise it if \"gaps\" keeps climbing. Higher values add delay."},
    {TESTSOUND, 0, L"Play a short tone on the chosen device."},
    {CONNECT, 0, L"Start receiving from the address above."},
    {DISCONNECT, 0, L"Stop receiving and free your place on the receiver for others."},
    {AUTORE, 0, L"After a network fault, try again up to eight times. It doesn't reconnect after a receiver's own time limit."},
    {RECORD, 0, L"Save the received signal, before decoding, as a WAV file. Press again to stop. Retuning starts a new file."},
    {PLAYREC, 0, L"Decode a recording as if it were being received now. This disconnects from the receiver."},
    {RECDIR, 0, L"Open the folder where recordings are kept."},
    {RECINFO, 0, L"How much has been recorded."},
    {ONTOP, 0, L"Keep this window in front of your radio software."},
    {AUTOFREQ, 0, L"RADE V2 only. Correct signals up to about 90 Hz off frequency, so they still decode. When off, only signals within about 31 Hz decode. RADE V1 always covers about 50 Hz."},
    {SYNCBIG, 0, L"Listening: no RADE signal yet. Off frequency: heard, but too far off to decode yet. In sync: decoding, and you should hear speech."},
    {SNRBIG, 0, L"Signal quality at the receiver. Higher is better."},
    {FREQADJ, 0, L"How far to move your transmitter. Green means within about 2 Hz. It assumes the receiver itself is accurate, so check with a second one."},
    {RADEINFO, 0, L"What the RADE decoder is doing."},
    {SMETER, 94, L"Signal strength at the receiver."},
    {SMETERLBL, 0, L"Signal strength at the receiver. ADC OVERLOAD means strong signals are overloading it."},
    {SPEECH, 94, L"Loudness of the decoded speech. It follows the sender's microphone level, not signal strength or Output gain, so use it to set your transmit audio."},
    {SPEECHLBL, 0, L"Aim for GOOD while talking normally. FreeDV's own AGC aims for an average near -26. LOW: raise the sender's microphone level. HIGH: lower it. It can't show distortion or transmitter drive."},
    {LEVEL, 94, L"Level of the sound being played."},
    {LEVELLBL, 0, L"Level of the sound being played. CLIPPING means it's too loud: lower Output gain."},
    {INFO, 0, L"Connection details. \"gaps\" counts breaks in the sound and should stay at 0. The other figures are for fault-finding."},
    {PANON, 0, L"Show the spectrum and waterfall. Takes effect the next time you connect."},
    {ZOOMOUT, 0, L"See more of the band. The mouse wheel does this too."},
    {ZOOMIN, 0, L"See less of the band, in more detail. The mouse wheel does this too."},
    {PANCENTRE, 0, L"Bring the view back to your frequency."},
};

void build() {
    HWND m = g_main;
    // Left: settings, top to bottom in the order you'd fill them in
    card(m, L"KiwiSDR", 12, 12, 700, 144);
    theme::setColor(mk(m, L"STATIC", L"FreeDV test tool by K6XOZ", SS_NOPREFIX | SS_RIGHT, 266, 19, 198, 18), theme::kDim);
    mk(m, L"BUTTON", L"Setup...", WS_TABSTOP, 476, 15, 98, 26, SETUP);
    mk(m, L"BUTTON", L"About", WS_TABSTOP, 580, 15, 118, 26, ABOUT);
    label(m, L"Address", 28, 44, 116);
    combo(m, 150, 44, 318, ADDR, {}, CBS_DROPDOWN);
    button(m, L"Public list...", 476, 44, 98, LISTBTN);
    button(m, L"Open in browser", 580, 44, 118, BROWSER);
    label(m, L"Password", 28, 78, 116);
    edit(m, 150, 78, 130, PW, ES_PASSWORD);
    label(m, L"Time-limit password", 300, 78, 126);
    edit(m, 430, 78, 130, TLPW, ES_PASSWORD);
    label(m, L"Name on Kiwi", 28, 112, 120);
    edit(m, 150, 112, 180, IDENT);
    hint(m, L"Blank passwords are fine for public Kiwis", 346, 112, 340);

    card(m, L"Tuning", 12, 164, 700, 110);
    mk(m, L"STATIC", L"", SS_NOPREFIX | SS_RIGHT | SS_ENDELLIPSIS, 300, 171, 398, 18, RIGINFO);
    label(m, L"Frequency kHz", 28, 196, 116);
    edit(m, 150, 196, 90, FREQ);
    combo(m, 248, 196, 74, MODE, {L"USB", L"LSB"});
    label(m, L"Passband Hz", 340, 196, 78);
    edit(m, 422, 196, 56, LOW);
    label(m, L"to", 486, 196, 14);
    edit(m, 506, 196, 56, HIGH);
    button(m, L"Tune", 586, 196, 112, TUNE);
    label(m, L"Bandwidth", 28, 230, 116);
    combo(m, 150, 230, 218, BANDWIDTH, {});
    for (auto& p : kBandwidths) SendMessageW(item(BANDWIDTH), CB_ADDSTRING, 0, (LPARAM)p.name);
    SendMessageW(item(BANDWIDTH), CB_ADDSTRING, 0, (LPARAM)L"Custom");
    check(m, L"Kiwi AGC", 386, 230, 86, AGC);
    label(m, L"Gain", 484, 230, 30);
    edit(m, 516, 230, 46, MGAIN);
    hint(m, L"Kiwi NR, NB: off", 588, 230, 112);

    card(m, L"Audio output", 12, 282, 700, 144);
    label(m, L"Output", 28, 314, 116);
    combo(m, 150, 314, 336, OUTMODE, {L"Decode RADE V2 here and play the speech", L"Decode RADE V1 here and play the speech", L"Send the Kiwi's audio to the FreeDV app"});
    mk(m, L"BUTTON", L"Analog listen (bypass modem)", WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE, 494, 314, 204, kRow, ANALOG);
    label(m, L"Device", 28, 348, 116);
    combo(m, 150, 348, 428, DEVICE, {});
    button(m, L"Refresh", 586, 348, 112, REFRESH);
    label(m, L"Output gain", 28, 382, 116);
    HWND g = mk(m, TRACKBAR_CLASSW, L"", WS_TABSTOP | TBS_NOTICKS, 143, 387, 220, kRow, GAIN);
    SendMessageW(g, TBM_SETRANGEMIN, FALSE, -30);
    SendMessageW(g, TBM_SETRANGEMAX, TRUE, 20);
    label(m, L"", 370, 382, 50, GAINLBL);
    label(m, L"Buffer ms", 436, 382, 60);
    combo(m, 500, 382, 78, BUFFER, {L"200", L"400", L"800", L"1500"});
    button(m, L"Test sound", 586, 382, 112, TESTSOUND);

    button(m, L"Connect", 12, 436, 110, CONNECT);
    theme::setAccent(item(CONNECT));
    button(m, L"Disconnect", 130, 436, 100, DISCONNECT);
    check(m, L"Reconnect if the connection drops", 250, 436, 240, AUTORE);
    check(m, L"Always on top", 590, 436, 120, ONTOP);

    mk(m, L"BUTTON", L"Record", WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE, 12, 470, 110, kRow, RECORD);
    button(m, L"Play recording...", 130, 470, 124, PLAYREC);
    button(m, L"Open folder", 262, 470, 100, RECDIR);
    label(m, L"", 378, 470, 330, RECINFO);
    theme::setColor(item(RECINFO), theme::kBad);

    card(m, L"Log", 12, 508, 700, 220);
    mk(m, L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 28, 540, 674, 178, LOG);
    theme::setColor(item(LOG), theme::kDim);
    theme::dressScroll(item(LOG));
    SendMessageW(item(LOG), EM_SETLIMITTEXT, 0, 0);

    // Right: what's happening, then the panadapter
    card(m, L"Status", 724, 12, 644, 230);
    label(m, L"Not connected", 790, 16, 380, STATUS);
    theme::setColor(item(STATUS), theme::kDim);
    check(m, L"Auto frequency adjust", 1184, 16, 172, AUTOFREQ);
    label(m, L"", 740, 41, 400, SYNCBIG, theme::hero, 36);
    label(m, L"", 1150, 41, 206, SNRBIG, theme::hero, 36);
    label(m, L"", 740, 80, 616, FREQADJ, theme::big, 24);
    label(m, L"", 740, 106, 616, RADEINFO);
    label(m, L"Signal", 740, 134, 90);
    mk(m, theme::kMeter, L"", 0, 834, 144, 250, 8, SMETER);
    theme::setColor(item(SMETER), theme::kGood);
    label(m, L"", 1098, 134, 258, SMETERLBL);
    label(m, L"Speech level", 740, 158, 90);
    mk(m, theme::kMeter, L"", 0, 834, 168, 250, 8, SPEECH);
    label(m, L"", 1098, 158, 258, SPEECHLBL);
    label(m, L"Output level", 740, 182, 90);
    mk(m, theme::kMeter, L"", 0, 834, 192, 250, 8, LEVEL);
    label(m, L"", 1098, 182, 258, LEVELLBL);
    label(m, L"", 740, 208, 616, INFO);
    theme::setColor(item(RADEINFO), theme::kDim);
    theme::setColor(item(INFO), theme::kDim);

    card(m, L"Panadapter", 724, 250, 644, 478);
    check(m, L"Show panadapter", 836, 255, 142, PANON);
    label(m, L"", 984, 255, 110, SPANLBL);
    button(m, L"Zoom out", 1116, 255, 78, ZOOMOUT);
    button(m, L"Zoom in", 1200, 255, 78, ZOOMIN);
    button(m, L"Center", 1284, 255, 72, PANCENTRE);
    g_pan.create(m, g_inst, g_font, S(736), S(290), S(620), S(406));
    hint(m, L"Click to tune. Drag the blue edges to set the bandwidth. Wheel zooms. Red line: dial frequency.", 740, 698, 616);
    g_zoom = std::clamp(_wtoi(getIni(L"zoom", L"12").c_str()), 0, kZoomMax);
    SendMessageW(item(PANON), BM_SETCHECK, getIni(L"panadapter", L"1") == L"1", 0);
    g_pan.onZoom = zoomBy;
    g_pan.onTune = [](PanTuning t) {
        setText(FREQ, fmt(L"%.3f", t.khz));
        setText(LOW, std::to_wstring(t.lo));
        setText(HIGH, std::to_wstring(t.hi));
        applyTuning();
    };

    for (auto& t : kTips) theme::tip(item(t.id), t.text, t.left);
    for (auto& s : kText) SetWindowTextW(item(s.id), getIni(s.key, s.def).c_str());
    for (int i = 0; i < 12; ++i)
        if (auto v = getIni((L"recent" + std::to_wstring(i)).c_str(), L""); !v.empty())
            SendMessageW(item(ADDR), CB_ADDSTRING, 0, (LPARAM)v.c_str());
    SetWindowTextW(item(ADDR), getIni(L"address", L"").c_str());
    SendMessageW(item(MODE), CB_SETCURSEL, getIni(L"mode", L"USB") == L"LSB" ? 1 : 0, 0);
    int b = (int)SendMessageW(item(BUFFER), CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)getIni(L"buffer_ms", L"400").c_str());
    SendMessageW(item(BUFFER), CB_SETCURSEL, b < 0 ? 1 : b, 0);
    SendMessageW(item(AGC), BM_SETCHECK, getIni(L"kiwi_agc", L"0") == L"1", 0);
    SendMessageW(item(AUTORE), BM_SETCHECK, getIni(L"auto_reconnect", L"1") == L"1", 0);
    SendMessageW(g, TBM_SETPOS, TRUE, _wtoi(getIni(L"gain_db", L"0").c_str()));
    EnableWindow(item(DISCONNECT), FALSE);
    EnableWindow(item(RECORD), FALSE);
    applyGain();
    syncBandwidth();
    setView(0);
    g_pan.clear(L"The panadapter appears here when connected");
    g_outMode = std::clamp(_wtoi(getIni(L"output_mode", L"0").c_str()), 0, 2);
    SendMessageW(item(OUTMODE), CB_SETCURSEL, outMenuIndex(), 0);
    showOutputMode();
    SendMessageW(item(AUTOFREQ), BM_SETCHECK, getIni(L"auto_frequency", L"1") == L"1", 0);
    SendMessageW(item(ONTOP), BM_SETCHECK, getIni(L"always_on_top", L"0") == L"1", 0);
    setOnTop();
    refreshDevices(false);
}

// ---- public list window
std::vector<KiwiRx> g_rx;
std::vector<size_t> g_rows;
int g_sort = 4;  // column index; 4 = distance
constexpr int kSortCols[] = {4, 3, 2, 0, 1};  // order of the "Sort by" menu
struct ListResult { std::vector<KiwiRx> rx; std::wstring err; };

std::wstring lower(std::wstring s) { CharLowerBuffW(s.data(), (DWORD)s.size()); return s; }
HWND litem(int id) { return GetDlgItem(g_list, id); }

void listView() {
    std::wstring grid = textOf(litem(L_LOC));
    auto me = gridToLatLon(narrow(grid));
    if (me) putIni(L"my_grid", grid);
    int menu = -1;  // clicking a column heading keeps the menu in step
    for (int i = 0; i < 5; ++i) if (kSortCols[i] == g_sort) menu = i;
    SendMessageW(litem(L_SORT), CB_SETCURSEL, menu, 0);
    std::wstring q = lower(textOf(litem(L_SEARCH)));
    bool freeOnly = SendMessageW(litem(L_FREE), BM_GETCHECK, 0, 0) == BST_CHECKED;
    double hz = _wtof(text(FREQ).c_str()) * 1000;
    std::vector<double> dist(g_rx.size(), 1e9);
    g_rows.clear();
    size_t noApps = 0;
    for (size_t i = 0; i < g_rx.size(); ++i) {
        auto& r = g_rx[i];
        if (hz > 0 && (hz < r.loHz || hz > r.hiHz)) continue;
        if (freeOnly && r.usersMax && r.users >= r.usersMax) continue;
        if (!q.empty() && lower(r.name + L" " + r.loc + L" " + r.url).find(q) == std::wstring::npos) continue;
        if (r.appSlots < 1) { ++noApps; continue; }  // the owner doesn't allow apps, so it would only refuse us
        if (me && r.latlon) dist[i] = distanceKm(*me, *r.latlon);
        g_rows.push_back(i);
    }
    std::stable_sort(g_rows.begin(), g_rows.end(), [&](size_t a, size_t b) {
        auto &x = g_rx[a], &y = g_rx[b];
        switch (g_sort) {
            case 0: return lower(x.name) < lower(y.name);
            case 1: return lower(x.loc) < lower(y.loc);
            case 2: return x.users < y.users;
            case 3: return x.snr > y.snr;
            case 5: return x.url < y.url;
            default: return dist[a] < dist[b];
        }
    });
    HWND v = litem(L_VIEW);
    SendMessageW(v, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(v);
    for (size_t k = 0; k < g_rows.size(); ++k) {
        auto& r = g_rx[g_rows[k]];
        std::wstring c[6] = {r.name, r.loc, fmt(L"%d/%d", r.users, r.usersMax), std::to_wstring(r.snr),
                             dist[g_rows[k]] < 1e8 ? fmt(L"%.0f", dist[g_rows[k]]) : L"", r.url};
        LVITEMW it{LVIF_TEXT, (int)k};
        it.pszText = c[0].data();
        ListView_InsertItem(v, &it);
        for (int j = 1; j < 6; ++j) ListView_SetItemText(v, (int)k, j, c[j].data());
    }
    SendMessageW(v, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(v, nullptr, TRUE);
    std::wstring st = fmt(L"%zu receivers cover %s kHz (%zu more don't accept apps). ", g_rows.size(), text(FREQ).c_str(), noApps);
    st += me ? L"Double-click to choose." : grid.empty() ? L"Enter your grid square to see and sort by distance."
                                                         : L"Grid squares look like IO91 or IO91wm.";
    SetWindowTextW(litem(L_STATUS), st.c_str());
}
void listLoad() {
    SetWindowTextW(litem(L_STATUS), L"Loading the list ...");
    std::thread([h = g_list] {
        auto* r = new ListResult;
        try { r->rx = fetchKiwiList(); } catch (const std::exception& e) { r->err = widen(e.what()); }
        if (!PostMessageW(h, WM_LIST_DONE, 0, (LPARAM)r)) delete r;
    }).detach();
}
void listChoose() {
    int i = ListView_GetNextItem(litem(L_VIEW), -1, LVNI_SELECTED);
    if (i < 0) return;
    SetWindowTextW(item(ADDR), g_rx[g_rows[i]].url.c_str());
    DestroyWindow(g_list);
}
void attachedMessage(HWND h, UINT m, LPARAM l);
LRESULT CALLBACK listProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    attachedMessage(h, m, l);
    if (LRESULT r; theme::handle(h, m, w, l, r)) return r;
    switch (m) {
        case WM_CREATE: {
            g_list = h;
            label(h, L"Search", 12, 10, 46);
            edit(h, 62, 10, 170, L_SEARCH);
            label(h, L"My grid", 250, 10, 50);
            edit(h, 304, 10, 90, L_LOC, ES_UPPERCASE);
            SendMessageW(litem(L_LOC), EM_SETLIMITTEXT, 8, 0);
            label(h, L"Sort by", 412, 10, 48);
            combo(h, 464, 10, 180, L_SORT, {L"Distance (nearest first)", L"Best SNR", L"Fewest users", L"Name", L"Location"});
            check(h, L"Free channel only", 662, 10, 150, L_FREE);
            SendMessageW(litem(L_FREE), BM_SETCHECK, 1, 0);
            button(h, L"Reload", 888, 10, 80, L_RELOAD);
            HWND v = mk(h, WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 12, 48, 956, 430, L_VIEW);
            theme::dressList(v);
            ListView_SetExtendedListViewStyle(v, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
            const wchar_t* hd[] = {L"Name", L"Location", L"Users", L"SNR dB", L"km", L"Address"};
            int wd[] = {330, 200, 55, 60, 60, 230};
            for (int i = 0; i < 6; ++i) {
                LVCOLUMNW c{LVCF_TEXT | LVCF_WIDTH};
                c.pszText = (LPWSTR)hd[i];
                c.cx = S(wd[i]);
                ListView_InsertColumn(v, i, &c);
            }
            label(h, L"", 12, 488, 700, L_STATUS);
            button(h, L"Use this Kiwi", 848, 488, 120, L_USE);
            theme::setAccent(litem(L_USE));
            theme::tip(litem(L_SEARCH), L"Show only receivers whose name, location or address contains this.", 50);
            theme::tip(litem(L_LOC), L"Your Maidenhead grid square, for example IO91 or IO91wm. It's used to work out distances.", 54);
            theme::tip(litem(L_SORT), L"The order of the list. You can also click a column heading.", 52);
            theme::tip(litem(L_FREE), L"Hide receivers that have no free place right now.");
            theme::tip(litem(L_RELOAD), L"Download the list again.");
            theme::tip(litem(L_USE), L"Use the selected receiver. Double-clicking it does the same.");
            SetWindowTextW(litem(L_LOC), getIni(L"my_grid", L"").c_str());
            listLoad();
            return 0;
        }
        case WM_LIST_DONE: {
            std::unique_ptr<ListResult> r((ListResult*)l);
            if (!r->err.empty()) { SetWindowTextW(litem(L_STATUS), r->err.c_str()); return 0; }
            g_rx = std::move(r->rx);
            listView();
            return 0;
        }
        case WM_COMMAND:
            if ((LOWORD(w) == L_SEARCH || LOWORD(w) == L_LOC) && HIWORD(w) == EN_CHANGE && !g_rx.empty()) SetTimer(h, 1, 250, nullptr);
            if (LOWORD(w) == L_FREE) listView();
            if (LOWORD(w) == L_SORT && HIWORD(w) == CBN_SELCHANGE) {
                g_sort = kSortCols[SendMessageW((HWND)l, CB_GETCURSEL, 0, 0)];
                listView();
            }
            if (LOWORD(w) == L_RELOAD) listLoad();
            if (LOWORD(w) == L_USE) listChoose();
            if (LOWORD(w) == IDCANCEL) DestroyWindow(h);
            return 0;
        case WM_TIMER: KillTimer(h, 1); listView(); return 0;
        case WM_NOTIFY: {
            auto* n = (NMHDR*)l;
            if (n->idFrom == L_VIEW && n->code == NM_DBLCLK) listChoose();
            else if (n->idFrom == L_VIEW && n->code == LVN_COLUMNCLICK) { g_sort = ((NMLISTVIEW*)l)->iSubItem; listView(); }
            return 0;
        }
        case WM_DESTROY: g_list = nullptr; g_rx.clear(); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
LRESULT CALLBACK aboutProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    attachedMessage(h, m, l);
    if (LRESULT r; theme::handle(h, m, w, l, r)) return r;
    static HBITMAP photo;
    switch (m) {
        case WM_CREATE: {
            g_about = h;
            photo = theme::picture(201, S(212), S(244));
            SendMessageW(mk(h, L"STATIC", L"", SS_BITMAP, 24, 24, 212, 244), STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)photo);
            mk(h, L"STATIC", L"Jimmy the shack cat", SS_NOPREFIX | SS_CENTER, 24, 274, 212, 20);
            label(h, kApp, 256, 14, 470, -1, theme::hero, 36);
            label(h, (L"Version " + widen(APP_VERSION) + L", by K6XOZ").c_str(), 256, 56, 470, -1, theme::big, 24);
            mk(h, L"STATIC", L"A test tool to support FreeDV testing. It lets you hear your own RADE V1 or V2 transmission as a distant "
                             L"KiwiSDR receives it, and shows sync, SNR, frequency error and speech level. It only receives.",
               SS_NOPREFIX, 256, 98, 472, 62);
            theme::setColor(mk(h, L"STATIC", L"This is an independent tool, not an official FreeDV or KiwiSDR program. RADE decoding uses FreeDV's own librade.dll.\r\n"
                                            L"Free software under the GNU GPL, version 2 or later, with no warranty.", SS_NOPREFIX, 256, 168, 472, 62), theme::kDim);
            button(h, L"Project page", 256, 264, 120, PROJECT);
            button(h, L"Close", 608, 264, 120, IDCANCEL);
            theme::setAccent(GetDlgItem(h, IDCANCEL));
            return 0;
        }
        case WM_COMMAND:
            if (LOWORD(w) == PROJECT) ShellExecuteW(h, L"open", L"https://github.com/Bubba-Zanetti/KiwiFreeDV", nullptr, nullptr, SW_SHOWNORMAL);
            if (LOWORD(w) == IDCANCEL) DestroyWindow(h);
            return 0;
        case WM_DESTROY: g_about = nullptr; DeleteObject(photo); photo = nullptr; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
constexpr int kMainW = 1380, kMainH = 740;
constexpr DWORD kFrame = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
RECT g_work;  // the part of the main screen that windows may use
bool g_pretend = false;  // /screen was used, so g_work is all there is
// Uses Windows' own scaling, or less if the window wouldn't fit the screen.
// "/screen 1366x728@96" on the command line pretends to have that usable area and scaling, for testing.
void chooseScale(const wchar_t* cmd) {
    g_dpi = GetDpiForSystem();
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &g_work, 0);
    if (const wchar_t* p = wcsstr(cmd, L"/screen ")) {
        int w = 0, h = 0, d = 0;
        if (swscanf_s(p, L"/screen %dx%d@%d", &w, &h, &d) == 3 && w > 300 && h > 200 && d >= 96) { g_work = {0, 0, w, h}; g_dpi = d; g_pretend = true; }
    }
    RECT f{};
    AdjustWindowRect(&f, kFrame, FALSE);
    const int w = g_work.right - g_work.left - (f.right - f.left), h = g_work.bottom - g_work.top - (f.bottom - f.top);
    if (w > 0 && h > 0) g_dpi = std::max(48, std::min({g_dpi, w * 96 / kMainW, h * 96 / kMainH}));
}
HWND makeWindow(const wchar_t* cls, const wchar_t* title, int cw, int ch) {
    RECT r{0, 0, S(cw), S(ch)};
    AdjustWindowRect(&r, kFrame, FALSE);
    const int w = r.right - r.left, h0 = r.bottom - r.top;
    const int x = std::max(g_work.left, (g_work.left + g_work.right - w) / 2), y = std::max(g_work.top, (g_work.top + g_work.bottom - h0) / 2);
    HWND h = CreateWindowExW(WS_EX_CONTROLPARENT, cls, title, kFrame, x, y, w, h0, nullptr, nullptr, g_inst, nullptr);
    theme::dressWindow(h);
    ShowWindow(h, SW_SHOW);
    return h;
}

// ---- attached windows: one at a time, held in place against the main window. Dragging either moves both.
HWND g_attached;
POINT g_offset;  // from the main window's corner to the attached one's
bool g_moving = false;
RECT visible(HWND h) {  // without the invisible border Windows puts around a window for resizing
    RECT r;
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r))) GetWindowRect(h, &r);
    return r;
}
void keepAttached() {  // the main window has moved
    if (!g_attached || g_moving) return;
    RECT m;
    GetWindowRect(g_main, &m);
    g_moving = true;
    SetWindowPos(g_attached, nullptr, m.left + g_offset.x, m.top + g_offset.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    g_moving = false;
}
void openAttached(HWND& var, const wchar_t* cls, const wchar_t* title, int cw, int ch) {
    if (var) { SetForegroundWindow(var); return; }
    if (g_attached) DestroyWindow(g_attached);
    constexpr DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT r{0, 0, S(cw), S(ch)};
    AdjustWindowRect(&r, style, FALSE);
    const int w = r.right - r.left, h0 = r.bottom - r.top;
    HWND h = CreateWindowExW(WS_EX_CONTROLPARENT, cls, title, style, 0, 0, w, h0, g_main, nullptr, g_inst, nullptr);
    if (!h) return;
    theme::dressWindow(h);
    const RECT v = visible(g_main);
    RECT work = g_work, m;
    MONITORINFO mi{sizeof mi};
    if (!g_pretend && GetMonitorInfoW(MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST), &mi)) work = mi.rcWork;
    // Beside the main window if there's room, or else over it, just below the row with the buttons that open these.
    GetWindowRect(g_main, &m);
    const int edge = v.left - m.left;  // the invisible border, which this window has too
    int x = v.left + S(12), y = v.top;
    if (v.right + w - 2 * edge <= work.right) x = v.right - edge;
    else if (v.left - w + 2 * edge >= work.left) x = v.left - w + edge;
    else {
        POINT p{0, S(44)};
        ClientToScreen(g_main, &p);
        y = p.y;
    }
    g_offset = {x - m.left, y - m.top};
    g_attached = h;
    SetWindowPos(h, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    ShowWindow(h, SW_SHOW);
}
// Call first in an attached window's procedure.
void attachedMessage(HWND h, UINT m, LPARAM l) {
    if (m == WM_MOVING && h == g_attached && !g_moving) {
        const RECT& r = *(const RECT*)l;
        g_moving = true;
        SetWindowPos(g_main, nullptr, r.left - g_offset.x, r.top - g_offset.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        g_moving = false;
    }
    if (m == WM_DESTROY && h == g_attached) g_attached = nullptr;
}

// ---- setup
std::vector<RigModel> g_models;
HWND ritem(int id) { return GetDlgItem(g_setup, id); }
void setupEnable() {
    const int k = (int)SendMessageW(ritem(R_KIND), CB_GETCURSEL, 0, 0);
    EnableWindow(ritem(R_ADDR), k == RIG_TCI);
    for (int id : {R_MODEL, R_PORT, R_BAUD}) EnableWindow(ritem(id), k == RIG_CAT);
}
void setupSave() {
    auto sel = [](int id) { return (int)SendMessageW(ritem(id), CB_GETCURSEL, 0, 0); };
    putIni(L"rig_kind", std::to_wstring(std::max(0, sel(R_KIND))));
    putIni(L"rig_sync", std::to_wstring(std::max(0, sel(R_SYNC))));
    putIni(L"rig_sideband", SendMessageW(ritem(R_SIDE), BM_GETCHECK, 0, 0) == BST_CHECKED ? L"1" : L"0");
    putIni(L"rig_autostart", SendMessageW(ritem(R_START), BM_GETCHECK, 0, 0) == BST_CHECKED ? L"1" : L"0");
    putIni(L"tci_address", textOf(ritem(R_ADDR)));
    putIni(L"cat_port", textOf(ritem(R_PORT)));
    putIni(L"cat_speed", std::to_wstring(_wtoi(textOf(ritem(R_BAUD)).c_str())));  // 0 for "Usual"
    if (const int i = sel(R_MODEL); i >= 0 && i < (int)g_models.size()) putIni(L"cat_model", std::to_wstring(g_models[i].id));
}
LRESULT CALLBACK setupProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    attachedMessage(h, m, l);
    if (LRESULT r; theme::handle(h, m, w, l, r)) return r;
    switch (m) {
        case WM_CREATE: {
            g_setup = h;
            theme::card(h, L"Rig control", {S(12), S(12), S(508), S(250)});
            label(h, L"Connect by", 28, 44, 110);
            combo(h, 150, 44, 342, R_KIND, {L"Nothing: tune by hand", L"CAT (serial port, or network)", L"TCI (ExpertSDR, Thetis and others)"});
            label(h, L"TCI address", 28, 78, 110);
            edit(h, 150, 78, 342, R_ADDR);
            label(h, L"CAT rig", 28, 112, 110);
            combo(h, 150, 112, 342, R_MODEL, {});
            label(h, L"CAT port", 28, 146, 110);
            combo(h, 150, 146, 150, R_PORT, {}, CBS_DROPDOWN);
            label(h, L"Speed", 320, 146, 50);
            combo(h, 376, 146, 116, R_BAUD, {L"Usual", L"4800", L"9600", L"19200", L"38400", L"57600", L"115200"});
            mk(h, L"STATIC", L"Two programs can't share a serial port. If FreeDV is using it, give this app a port of its own, such as a second "
                             L"virtual port from your radio software.", SS_NOPREFIX, 28, 184, 464, 56);
            theme::card(h, L"Keep in step", {S(12), S(258), S(508), S(396)});
            label(h, L"Direction", 28, 290, 110);
            combo(h, 150, 290, 342, R_SYNC, {L"The Kiwi follows the rig", L"The rig follows this app", L"Both ways"});
            check(h, L"Sideband as well as frequency", 28, 324, 464, R_SIDE);
            check(h, L"Connect to the rig when this app starts", 28, 356, 464, R_START);
            mk(h, L"STATIC", L"", SS_NOPREFIX, 14, 408, 492, 40, R_STATUS);
            button(h, L"Disconnect rig", 12, 454, 120, R_DISCONNECT);
            button(h, L"Save and connect", 252, 454, 140, R_CONNECT);
            button(h, L"Close", 400, 454, 108, IDCANCEL);
            theme::setAccent(ritem(R_CONNECT));
            theme::tip(ritem(R_ADDR), L"Where the radio software's TCI server is, for example localhost:50001. Its TCI settings show the port.", 122);
            theme::tip(ritem(R_MODEL), L"Your transceiver, or the one your radio software pretends to be. Type its maker's first letter to jump down the list. Hamlib NET rigctl is for a rigctld server.", 122);
            theme::tip(ritem(R_PORT), L"The serial port, for example COM12. For a network rig, type its address, such as localhost:4532.", 122);
            theme::tip(ritem(R_BAUD), L"Must match the rig's own setting. Virtual ports usually don't care.", 56);
            theme::tip(ritem(R_SYNC), L"Which one leads. When the rig follows this app, tuning here moves your transceiver. It is never keyed.", 122);
            theme::tip(ritem(R_SIDE), L"Untick this if your transceiver's mode doesn't tell you the sideband.");
            g_models = rigModels();
            const unsigned model = (unsigned)_wtoi(getIni(L"cat_model", L"0").c_str());
            for (size_t i = 0; i < g_models.size(); ++i) {
                SendMessageW(ritem(R_MODEL), CB_ADDSTRING, 0, (LPARAM)widen(g_models[i].name).c_str());
                if (g_models[i].id == model) SendMessageW(ritem(R_MODEL), CB_SETCURSEL, i, 0);
            }
            for (auto& p : serialPorts()) SendMessageW(ritem(R_PORT), CB_ADDSTRING, 0, (LPARAM)p.c_str());
            SetWindowTextW(ritem(R_PORT), getIni(L"cat_port", L"").c_str());
            SetWindowTextW(ritem(R_ADDR), getIni(L"tci_address", L"localhost:50001").c_str());
            const int b = (int)SendMessageW(ritem(R_BAUD), CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)getIni(L"cat_speed", L"0").c_str());
            SendMessageW(ritem(R_BAUD), CB_SETCURSEL, std::max(0, b), 0);
            SendMessageW(ritem(R_KIND), CB_SETCURSEL, std::clamp(_wtoi(getIni(L"rig_kind", L"0").c_str()), 0, 2), 0);
            SendMessageW(ritem(R_SYNC), CB_SETCURSEL, rigSync(), 0);
            SendMessageW(ritem(R_SIDE), BM_SETCHECK, rigSideband(), 0);
            SendMessageW(ritem(R_START), BM_SETCHECK, getIni(L"rig_autostart", L"1") == L"1", 0);
            setupEnable();
            showRig();
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(w)) {
                case R_KIND: if (HIWORD(w) == CBN_SELCHANGE) setupEnable(); break;
                // These two apply at once; the connection itself waits for the button.
                case R_SYNC: if (HIWORD(w) == CBN_SELCHANGE) { putIni(L"rig_sync", std::to_wstring(SendMessageW(ritem(R_SYNC), CB_GETCURSEL, 0, 0))); followRig(); } break;
                case R_SIDE: putIni(L"rig_sideband", SendMessageW(ritem(R_SIDE), BM_GETCHECK, 0, 0) == BST_CHECKED ? L"1" : L"0"); followRig(); break;
                case R_START: putIni(L"rig_autostart", SendMessageW(ritem(R_START), BM_GETCHECK, 0, 0) == BST_CHECKED ? L"1" : L"0"); break;
                case R_CONNECT: setupSave(); startRig(); break;
                case R_DISCONNECT: stopRig(); break;
                case IDCANCEL: DestroyWindow(h); break;
            }
            return 0;
        case WM_DESTROY: g_setup = nullptr; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

LRESULT CALLBACK mainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (LRESULT r; theme::handle(h, m, w, l, r)) return r;
    switch (m) {
        case WM_CREATE:
            g_main = h;
            build();
            if (getIni(L"rig_autostart", L"1") == L"1") startRig();
            SetTimer(h, T_POLL, 150, nullptr);
            return 0;
        case WM_TIMER:
            if (w == T_POLL) poll();
            if (w == T_RECONNECT) { KillTimer(h, T_RECONNECT); log(L"Reconnecting ..."); startSession(); }
            if (w == T_START_AUDIO) startAudio();
            if (w == T_RIG) { KillTimer(h, T_RIG); followRig(); }
            return 0;
        case WM_MOVE: keepAttached(); return 0;
        case WM_RIG_STATE: {
            std::unique_ptr<RigLink::State> s((RigLink::State*)l);
            if (w != g_rigSession) return 0;
            g_rigNow = *s;
            showRig();
            SetTimer(h, T_RIG, 300, nullptr);  // while the dial is turning, wait for it to settle
            return 0;
        }
        case WM_RIG_STATUS: {
            std::unique_ptr<std::wstring> s((std::wstring*)l);
            if (w != g_rigSession) return 0;
            g_rigLinked = (*s)[0] == L'+';
            if (!g_rigLinked) g_rigNow = {};
            g_rigText = (g_rigLinked ? L"Connected to " : L"") + s->substr(1) + (g_rigLinked ? L"." : L" Still trying.");
            log(g_rigLinked ? L"Rig connected: " + s->substr(1) : s->substr(1));
            showRig();
            return 0;
        }
        case WM_PAN_READY: if (w == g_session) startAudio(); return 0;
        case WM_PAN_ROW: {
            std::unique_ptr<WaterfallRow> r((WaterfallRow*)l);
            if (w == g_session) g_pan.addRow(std::move(*r));
            return 0;
        }
        case WM_PLAY_END:
            if (w != g_session) return 0;
            setIdle(L"Not connected");
            log(L"Playback finished.");
            return 0;
        case WM_TEST_DONE: {
            std::unique_ptr<std::wstring> s((std::wstring*)l);
            EnableWindow(item(TESTSOUND), TRUE);
            if (!s->empty()) error(L"The test sound didn't play: " + *s);
            return 0;
        }
        case WM_PAN_CLOSED: {
            std::unique_ptr<std::wstring> s((std::wstring*)l);
            if (w != g_session) return 0;
            g_wf.reset();
            g_pan.clear(L"No panadapter: " + *s);
            log(L"Panadapter: " + *s);
            startAudio();
            return 0;
        }
        case WM_KIWI_STATUS:
        case WM_KIWI_CLOSED:
        case WM_AUDIO_FAIL: {
            std::unique_ptr<std::wstring> s((std::wstring*)l);
            if (w != g_session) return 0;
            if (m == WM_KIWI_STATUS) { setText(STATUS, *s); log(*s); }
            else if (m == WM_KIWI_CLOSED) onClosed(*s);
            else onClosed(L"RSound output: " + *s);  // e.g. VoiceMeeter's engine restarted: retry
            return 0;
        }
        case WM_HSCROLL: applyGain(); return 0;
        case WM_COMMAND:
            switch (LOWORD(w)) {
                case IDOK: {  // Enter key
                    int f = GetDlgCtrlID(GetFocus());
                    if (f == FREQ || f == LOW || f == HIGH) applyTuning();
                    else if (f == MGAIN) applyAgc();
                    break;
                }
                case TUNE: applyTuning(); break;
                case MODE: if (HIWORD(w) == CBN_SELCHANGE) applyTuning(); break;
                case LOW: case HIGH: if (HIWORD(w) == EN_CHANGE && item(BANDWIDTH)) syncBandwidth(); break;
                case BANDWIDTH:
                    if (int i = comboSel(BANDWIDTH); HIWORD(w) == CBN_SELCHANGE && i >= 0 && i < kPresets) {
                        setText(LOW, std::to_wstring(kBandwidths[i].lo));
                        setText(HIGH, std::to_wstring(kBandwidths[i].hi));
                        applyTuning();
                    }
                    break;
                case ZOOMIN: zoomBy(1); break;
                case ZOOMOUT: zoomBy(-1); break;
                case PANCENTRE: zoomBy(0); break;
                case PANON: if (g_client) log(L"The panadapter setting takes effect the next time you connect."); break;
                case AGC: applyAgc(); break;
                case REFRESH: refreshDevices(); break;
                case DEVICE: if (HIWORD(w) == CBN_SELCHANGE) changeDevice(); break;
                case ANALOG: changeAnalog(); break;
                case TESTSOUND: testSound(); break;
                case ONTOP: setOnTop(); break;
                case AUTOFREQ: changeAutoFreq(); break;
                case OUTMODE: if (HIWORD(w) == CBN_SELCHANGE) changeOutputMode(); break;
                case CONNECT: connect(); break;
                case DISCONNECT: {
                    const bool playing = g_player != nullptr;
                    setIdle(L"Not connected");
                    log(playing ? L"Playback stopped." : L"Disconnected.");
                    break;
                }
                case RECORD: toggleRecording(); break;
                case PLAYREC: chooseRecording(); break;
                case RECDIR: ShellExecuteW(g_main, L"open", recordingsDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
                case BROWSER: openBrowser(); break;
                case ABOUT: openAttached(g_about, L"KiwiFreeDVAbout", L"About", 752, 316); break;
                case SETUP: openAttached(g_setup, L"KiwiFreeDVSetup", L"Setup", 520, 494); break;
                case LISTBTN: openAttached(g_list, L"KiwiFreeDVList", L"Public KiwiSDR receivers", 980, 528); break;
            }
            return 0;
        case WM_CLOSE:
            saveSettings();
            stopSession();
            stopRig();
            g_rec.stop();
            DestroyWindow(h);
            return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR cmd, int) {
    g_inst = inst;
    INITCOMMONCONTROLSEX ic{sizeof ic, ICC_WIN95_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&ic);
    chooseScale(cmd);
    theme::init(inst, g_dpi);
    g_font = theme::body;
    initIni(cmd);
    WNDCLASSW wc{};
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpfnWndProc = mainProc;
    wc.lpszClassName = L"KiwiFreeDVMain";
    RegisterClassW(&wc);
    wc.lpfnWndProc = listProc;
    wc.lpszClassName = L"KiwiFreeDVList";
    RegisterClassW(&wc);
    wc.lpfnWndProc = aboutProc;
    wc.lpszClassName = L"KiwiFreeDVAbout";
    RegisterClassW(&wc);
    wc.lpfnWndProc = setupProc;
    wc.lpszClassName = L"KiwiFreeDVSetup";
    RegisterClassW(&wc);
    makeWindow(L"KiwiFreeDVMain", (std::wstring(kApp) + L"  v" + widen(APP_VERSION)).c_str(), kMainW, kMainH);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if ((g_attached && IsDialogMessageW(g_attached, &msg)) || IsDialogMessageW(g_main, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
