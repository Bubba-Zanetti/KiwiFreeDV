// Part of KiwiSDR FreeDV, GPL-2.0-or-later.
#include "rig.h"
#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <thread>
#include "freedv_dll.h"
#include "kiwi_list.h"

namespace {
// Declarations from Hamlib 4's rig.h.
struct RIG;
using hamlib_token_t = long;
constexpr unsigned VFO_CURR = 1u << 29;
constexpr long PASSBAND_NOCHANGE = -1;
enum { CAPS_MFG = 1, CAPS_MODEL = 2 };
struct Api {
    RIG*(*init)(unsigned);
    int (*open)(RIG*);
    int (*close)(RIG*);
    int (*cleanup)(RIG*);
    int (*set_conf)(RIG*, hamlib_token_t, const char*);
    hamlib_token_t (*token_lookup)(RIG*, const char*);
    int (*get_freq)(RIG*, unsigned, double*);
    int (*set_freq)(RIG*, unsigned, double);
    int (*get_mode)(RIG*, unsigned, unsigned long long*, long*);
    int (*set_mode)(RIG*, unsigned, unsigned long long, long);
    int (*get_ptt)(RIG*, unsigned, int*);
    const char*(*strrmode)(unsigned long long);
    unsigned long long (*parse_mode)(const char*);
    void (*set_debug)(int);
    int (*load_all_backends)();
    int (*set_cache_timeout_ms)(RIG*, int, int);
    int (*list_foreach_model)(int (*)(unsigned, void*), void*);
    const char*(*get_caps_cptr)(unsigned, int);
};
const Api* api() {  // null if Hamlib isn't there
    static Api a{};
    static const bool ok = [] {
        HMODULE h = loadFreeDVDll(L"libhamlib-4.dll");
        if (!h) return false;
        bool all = true;
        auto get = [&](auto& fn, const char* n) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(reinterpret_cast<void*>(GetProcAddress(h, n)));
            all = all && fn;
        };
        get(a.init, "rig_init");
        get(a.open, "rig_open");
        get(a.close, "rig_close");
        get(a.cleanup, "rig_cleanup");
        get(a.set_conf, "rig_set_conf");
        get(a.token_lookup, "rig_token_lookup");
        get(a.get_freq, "rig_get_freq");
        get(a.set_freq, "rig_set_freq");
        get(a.get_mode, "rig_get_mode");
        get(a.set_mode, "rig_set_mode");
        get(a.get_ptt, "rig_get_ptt");
        get(a.strrmode, "rig_strrmode");
        get(a.parse_mode, "rig_parse_mode");
        get(a.set_debug, "rig_set_debug");
        get(a.load_all_backends, "rig_load_all_backends");
        get(a.set_cache_timeout_ms, "rig_set_cache_timeout_ms");
        get(a.list_foreach_model, "rig_list_foreach_model");
        get(a.get_caps_cptr, "rig_get_caps_cptr");
        if (!all) return false;
        a.set_debug(0);
        a.load_all_backends();
        return true;
    }();
    return ok ? &a : nullptr;
}
std::string modelName(const Api& a, unsigned id) {
    const char *m = a.get_caps_cptr(id, CAPS_MFG), *n = a.get_caps_cptr(id, CAPS_MODEL);
    return std::string(m ? m : "?") + " " + (n ? n : "?");
}
std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
std::string whyCat(int e) {
    switch (std::abs(e)) {
        case 5: case 8: case 9: return "the rig didn't answer. Check that it's on, and the rig, port and speed";
        case 6: return "the port couldn't be opened. Another program may be using it";
        case 1: case 2: return "those settings don't suit this rig";
        default: return "Hamlib error " + std::to_string(std::abs(e));
    }
}
struct Lost { std::string text; };  // the link failed, for this reason
}  // namespace

std::vector<RigModel> rigModels() {
    std::vector<RigModel> v;
    const Api* a = api();
    if (!a) return v;
    a->list_foreach_model([](unsigned id, void* p) { ((std::vector<RigModel>*)p)->push_back({id, {}}); return 1; }, &v);
    for (auto& r : v) r.name = modelName(*a, r.id);
    std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return lower(x.name) < lower(y.name); });
    return v;
}
std::vector<std::wstring> serialPorts() {
    std::vector<std::wstring> v;
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &k)) return v;
    wchar_t name[256], port[256];
    for (DWORD i = 0;; ++i) {
        DWORD n = 256, bytes = sizeof port - 2, type = 0;
        if (RegEnumValueW(k, i, name, &n, nullptr, &type, (BYTE*)port, &bytes)) break;
        port[bytes / 2] = 0;
        if (type == REG_SZ) v.push_back(port);
    }
    RegCloseKey(k);
    std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.size() != y.size() ? x.size() < y.size() : x < y; });
    return v;
}

int sidebandOf(const std::string& mode) {
    const std::string m = lower(mode);
    if (m.find("usb") != m.npos) return 0;
    if (m.find("lsb") != m.npos) return 1;
    for (const char* p : {"dig", "rad", "freedv", "fdv", "data"})
        if (m.rfind(p, 0) == 0) return m.back() == 'u' ? 0 : m.back() == 'l' ? 1 : -1;
    return -1;
}
std::string otherSideband(const std::string& mode) {
    const int s = sidebandOf(mode);
    if (s < 0) return mode;
    std::string o = mode;
    size_t i = lower(mode).find(s ? "lsb" : "usb");
    if (i == mode.npos) i = mode.size() - 1;
    const bool up = isupper((unsigned char)o[i]) != 0;
    o[i] = s ? (up ? 'U' : 'u') : (up ? 'L' : 'l');
    return o;
}

void RigLink::start() {
    // As with KiwiClient, the thread owns a reference, so stop() never waits for a rig that doesn't answer.
    std::thread([self = shared_from_this()] { self->run(); }).detach();
}
void RigLink::stop() {
    { std::lock_guard l(m_); stop_ = true; }
    cv_.notify_all();
    closeTci();
}
bool RigLink::rest(int ms) {
    std::unique_lock l(m_);
    cv_.wait_for(l, std::chrono::milliseconds(ms), [this] { return stop_ || want_.has_value(); });
    return !stop_;
}
void RigLink::tune(long long hz, int sideband) {
    {
        std::lock_guard l(m_);
        if (!last_.hz) return;  // not connected yet
        const int now = sidebandOf(last_.mode);
        const bool pending = asked_ && Clock::now() - askedAt_ < std::chrono::seconds(1);
        if (pending ? asked_->hz == hz && asked_->sideband == sideband : last_.hz == hz && (now < 0 || now == sideband)) return;
        want_ = Want{hz, sideband};
    }
    cv_.notify_all();
    if (!cfg_.tci) return;
    std::optional<Want> w;
    State s;
    {
        std::lock_guard l(m_);
        std::swap(w, want_);
        if (!w || transmitting_) return;
        s = last_;
        asked_ = w;
        askedAt_ = Clock::now();
    }
    if (const int b = sidebandOf(s.mode); b >= 0 && b != w->sideband) sendTci("modulation:0," + otherSideband(s.mode) + ";");
    if (s.hz != w->hz) sendTci("vfo:0,0," + std::to_string(w->hz) + ";");
}
void RigLink::report(const State& s) {
    {
        std::lock_guard l(m_);
        if (asked_) {
            const int b = sidebandOf(s.mode);
            const bool done = std::llabs(s.hz - asked_->hz) < 100 && (b < 0 || b == asked_->sideband);
            if (!done && Clock::now() - askedAt_ < std::chrono::seconds(1)) return;
            asked_.reset();
        }
        if (s == last_) return;
        last_ = s;
    }
    if (!stop_) onState(s);
}
void RigLink::run() {
    std::string told;
    while (!stop_) {
        linked_ = false;
        transmitting_ = false;
        std::string why;
        try { cfg_.tci ? runTci() : runCat(); }
        catch (const Lost& e) { why = e.text; }
        catch (const std::exception& e) { why = e.what(); }
        closeTci();
        if (stop_) return;
        { std::lock_guard l(m_); last_ = {}; want_.reset(); asked_.reset(); }  // so the next connection reports afresh
        why = (linked_ ? "Rig connection lost: " : "No rig: ") + why + ".";
        if (why != told || linked_) onStatus(false, told = why);
        for (int i = 0; i < 6 && !stop_; ++i) {  // try again in 3 s
            std::unique_lock l(m_);
            cv_.wait_for(l, std::chrono::milliseconds(500), [this] { return stop_.load(); });
        }
    }
}

// ---- CAT, by way of Hamlib
void RigLink::runCat() {
    const Api* a = api();
    if (!a) throw Lost{"CAT needs libhamlib-4.dll, which comes with FreeDV 3.0"};
    struct Rig {
        const Api& a;
        RIG* r;
        bool open = false;
        ~Rig() { if (r) { if (open) a.close(r); a.cleanup(r); } }
    } rig{*a, a->init(cfg_.model)};
    if (!rig.r) throw Lost{"choose the rig in Setup"};
    auto conf = [&](const char* k, const std::string& v) { return a->set_conf(rig.r, a->token_lookup(rig.r, k), v.c_str()); };
    conf("rig_pathname", cfg_.address);
    if (cfg_.baud) conf("serial_speed", std::to_string(cfg_.baud));
    conf("ptt_type", "RIG");      // ask the rig whether it's transmitting, and leave the port's control lines out of it
    conf("retry", "1");
    if (int e = a->open(rig.r)) throw Lost{whyCat(e)};
    rig.open = true;
    a->set_cache_timeout_ms(rig.r, 0, 0);  // ask the rig every time. Has no effect on network rigs
    State s;
    Clock::time_point failedAt{};
    for (int fails = 0; !stop_;) {
        const auto asked = Clock::now();
        std::optional<Want> w;
        { std::lock_guard l(m_); std::swap(w, want_); }
        int ptt = 0;
        if (w && !(a->get_ptt(rig.r, VFO_CURR, &ptt) == 0 && ptt)) {
            { std::lock_guard l(m_); asked_ = w; askedAt_ = Clock::now(); }
            if (const int b = sidebandOf(s.mode); b >= 0 && b != w->sideband)
                if (const auto to = a->parse_mode(otherSideband(s.mode).c_str())) a->set_mode(rig.r, VFO_CURR, to, PASSBAND_NOCHANGE);
            a->set_freq(rig.r, VFO_CURR, (double)w->hz);
        }
        double hz = 0;
        unsigned long long mode = 0;
        long width = 0;
        const int e = a->get_freq(rig.r, VFO_CURR, &hz);
        if (e || hz <= 0) {
            // For a second after a failure Hamlib answers from memory, so successes in between prove nothing.
            fails = asked - failedAt < std::chrono::seconds(3) ? fails + 1 : 1;
            failedAt = Clock::now();
            if (fails >= 3) throw Lost{linked_ ? "the rig stopped answering" : whyCat(e ? e : 5)};
        } else {
            s.hz = std::llround(hz);
            if (!a->get_mode(rig.r, VFO_CURR, &mode, &width))  // some rigs can't say
                if (const char* n = a->strrmode(mode)) s.mode = n;
            if (!linked_) { linked_ = true; onStatus(true, modelName(*a, cfg_.model)); }
            report(s);
        }
        if (!rest(300)) return;
    }
}

// ---- TCI: a WebSocket that announces changes as "name:values;"
void RigLink::closeTci() {
    std::lock_guard l(hm_);
    if (ws_) WinHttpWebSocketShutdown(ws_, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
    for (void** h : {&ws_, &hr_, &hc_, &hs_})
        if (*h) { WinHttpCloseHandle(*h); *h = nullptr; }
}
void RigLink::sendTci(const std::string& s) {
    std::lock_guard l(hm_);
    if (ws_) WinHttpWebSocketSend(ws_, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, (void*)s.data(), (DWORD)s.size());
}
void RigLink::tciCommand(const std::string& c) {
    const size_t p = c.find(':');
    const std::string name = lower(c.substr(0, p));
    std::vector<std::string> v;
    for (size_t i = p; i != c.npos;) {
        const size_t e = c.find(',', i + 1);
        v.push_back(c.substr(i + 1, e == c.npos ? e : e - i - 1));
        i = e;
    }
    // Receiver 0, channel 0 is the main VFO.
    if (name == "vfo" && v.size() > 2 && atoi(v[0].c_str()) == 0 && atoi(v[1].c_str()) == 0) tci_.hz = std::llround(atof(v[2].c_str()));
    else if (name == "modulation" && v.size() > 1 && atoi(v[0].c_str()) == 0) tci_.mode = v.back();
    else if (name == "trx" && v.size() > 1 && atoi(v[0].c_str()) == 0) transmitting_ = lower(v[1]) == "true";
    else if (name == "device" && !v.empty()) device_ = v[0];
    else if (name == "ready") ready_ = true;
}
void RigLink::runTci() {
    std::string host = cfg_.address;
    int port = 50001;
    if (const size_t p = host.find("://"); p != host.npos) host.erase(0, p + 3);
    if (const size_t p = host.find('/'); p != host.npos) host.resize(p);
    if (const size_t p = host.rfind(':'); p != host.npos) { port = atoi(host.c_str() + p + 1); host.resize(p); }
    if (host.empty() || port < 1 || port > 65535) throw Lost{"the TCI address should look like localhost:50001"};
    if (lower(host) == "localhost") host = "127.0.0.1";  // saves a wait for the IPv6 address
    HINTERNET req;
    {
        std::lock_guard l(hm_);
        if (stop_) return;
        hs_ = WinHttpOpen(L"KiwiSDRFreeDV", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
        if (hs_) WinHttpSetTimeouts(hs_, 5000, 5000, 5000, 5000);
        if (hs_) hc_ = WinHttpConnect(hs_, widen(host).c_str(), (INTERNET_PORT)port, 0);
        if (hc_) hr_ = WinHttpOpenRequest(hc_, L"GET", L"/", nullptr, nullptr, nullptr, 0);
        if (!hr_ || !WinHttpSetOption(hr_, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) throw Lost{"networking couldn't start"};
        req = hr_;
    }
    if (!WinHttpSendRequest(req, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(req, nullptr))
        throw Lost{"no TCI at " + host + ":" + std::to_string(port) + ". Check that TCI is turned on in the radio software"};
    DWORD code = 0, len = sizeof code;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &len, nullptr);
    if (code != 101) throw Lost{"something else is using " + host + ":" + std::to_string(port) + ", not TCI"};
    HINTERNET ws;
    {
        std::lock_guard l(hm_);
        if (stop_) return;
        DWORD never = 0;
        WinHttpSetOption(req, WINHTTP_OPTION_RECEIVE_TIMEOUT, &never, sizeof never);  // TCI is silent until something changes
        ws = ws_ = WinHttpWebSocketCompleteUpgrade(req, 0);
        if (!ws) throw Lost{"the TCI connection couldn't be opened"};
    }
    tci_ = {};
    device_.clear();
    ready_ = false;
    std::vector<char> buf(65536);
    std::string msg;
    while (!stop_) {
        DWORD n = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
        const DWORD e = WinHttpWebSocketReceive(ws, buf.data(), (DWORD)buf.size(), &n, &type);
        if (stop_) return;
        if (e != NO_ERROR || type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) throw Lost{"the radio software closed it"};
        if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE)
            continue;  // audio or IQ, which we never ask for
        msg.append(buf.data(), n);
        if (msg.size() > 1'000'000) throw Lost{"that address doesn't speak TCI"};
        for (size_t p; (p = msg.find(';')) != msg.npos; msg.erase(0, p + 1)) {
            std::string c = msg.substr(0, p);
            c.erase(0, c.find_first_not_of(" \r\n"));
            if (!c.empty()) tciCommand(c);
        }
        if (tci_.hz <= 0 || (!ready_ && tci_.mode.empty())) continue;  // wait for the opening list to finish
        if (!linked_) { linked_ = true; onStatus(true, device_.empty() ? "TCI" : device_ + " by TCI"); }
        report(tci_);
    }
}
