// Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#include "kiwi_client.h"
#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <vector>
#include "kiwi_list.h"

static std::string quote(const std::string& s) {
    std::string o;
    char b[4];
    for (unsigned char c : s) {
        if ((c < 128 && isalnum(c)) || strchr("-_.~", c)) o += (char)c;
        else { snprintf(b, sizeof b, "%%%02X", c); o += b; }
    }
    return o;
}
static std::string unquote(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else o += s[i];
    }
    return o;
}

KiwiAddress parseKiwiAddress(std::string t) {
    auto bad = [] { return std::runtime_error("Enter a KiwiSDR address, e.g. mykiwi.example.org:8073"); };
    t.erase(0, t.find_first_not_of(" \t\r\n"));
    t.erase(t.find_last_not_of(" \t\r\n") + 1);
    KiwiAddress a;
    if (auto p = t.find("://"); p != t.npos) {
        std::string sch = t.substr(0, p);
        for (auto& c : sch) c = (char)tolower((unsigned char)c);
        a.secure = sch == "https" || sch == "wss";
        if (!a.secure && sch != "http" && sch != "ws") throw bad();
        // A web link without a port means the web default, as in a browser.
        a.port = a.secure ? 443 : 80;
        t = t.substr(p + 3);
    }
    size_t e = t.find_first_of("/?#");
    std::string hp = t.substr(0, e), rest = e == t.npos ? "" : t.substr(e);
    if (auto p = hp.rfind(':'); p != hp.npos) {
        std::string ps = hp.substr(p + 1);
        if (ps.empty() || ps.size() > 5 || ps.find_first_not_of("0123456789") != ps.npos) throw bad();
        a.port = atoi(ps.c_str());
        hp.resize(p);
    }
    if (hp.empty() || a.port < 1 || a.port > 65535 || hp.find_first_of(" @") != hp.npos) throw bad();
    a.host = hp;
    for (size_t i = 0; (i = rest.find_first_of("?&", i)) != rest.npos; ++i) {
        if (rest.compare(i + 1, 2, "f=") && rest.compare(i + 1, 2, "F=")) continue;
        const char* s = rest.c_str() + i + 3;
        char* end;
        double f = strtod(s, &end);
        if (end != s && f > 0) a.freqKhz = f;
        for (const char* m : {"usb", "lsb"})
            if (!_strnicmp(end, m, 3)) a.mode = m;
    }
    return a;
}

void KiwiClient::start() {
    // The thread owns a reference, so stop() never has to wait for a slow DNS lookup.
    std::thread([self = shared_from_this()] { self->run(); }).detach();
}

void KiwiClient::stop() {
    stop_ = true;
    closeHandles();  // unblocks the receive call
}

void KiwiClient::closeHandles() {
    std::lock_guard l(hm_);
    if (ws_) WinHttpWebSocketShutdown(ws_, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
    for (void** h : {&ws_, &hr_, &hc_, &hs_})
        if (*h) { WinHttpCloseHandle(*h); *h = nullptr; }
}

std::string KiwiClient::version() {
    std::lock_guard l(sm_);
    return vmaj_.empty() ? "?" : vmaj_ + "." + vmin_;
}

void KiwiClient::send(const std::string& s) {
    if (trace) trace("> " + (s.rfind("SET auth", 0) == 0 ? std::string("SET auth ...") : s));
    std::lock_guard l(hm_);
    if (ws_) WinHttpWebSocketSend(ws_, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, (void*)s.data(), (DWORD)s.size());
}

void KiwiClient::tune(double khz, const std::string& mode, int lo, int hi) {
    if (mode == "lsb") { int t = lo; lo = -hi; hi = -t; }  // LSB passband sits below the carrier
    { std::lock_guard l(sm_); khz_ = khz; mode_ = mode; low_ = lo; high_ = hi; }
    if (ready_) sendTuning();
}
void KiwiClient::setAgc(bool on, int g) {
    { std::lock_guard l(sm_); agc_ = on; gain_ = std::clamp(g, 0, 120); }
    if (ready_) sendAgc();
}
void KiwiClient::setView(int zoom, double khz) {
    { std::lock_guard l(sm_); zoom_ = std::clamp(zoom, 0, kMaxZoom); viewKhz_ = khz; }
    if (ready_) sendView();
}
void KiwiClient::sendView() {
    char b[80];
    { std::lock_guard l(sm_);
      // Keep the whole view inside the band
      const int z = std::min(zoom_, zoomCap_);
      const double half = bandHz_ / 2000 / (1 << z);
      snprintf(b, sizeof b, "SET zoom=%d cf=%.3f", z, std::clamp(viewKhz_ - offset_, half, std::max(half, bandHz_ / 1000 - half))); }
    send(b);
}
void KiwiClient::beginAudio() {
    // Everything that would alter the signal is switched off explicitly.
    for (const char* s : {"SET squelch=0 param=0.00", "SET genattn=0", "SET gen=0 mix=-1", "SET nb algo=0", "SET nr algo=0",
                          "SET de_emp=0 nfm=0", "SET mute=0"}) send(s);
    send("SET ident_user=" + quote(cfg_.ident));
    ready_ = true;
    sendTuning();
    sendAgc();
    send("SET compression=0");
    send("SET keepalive");
    if (!stop_) onStatus("Receiving from " + cfg_.addr.host + ":" + std::to_string(cfg_.addr.port));
}
void KiwiClient::sendTuning() {
    char b[160];
    { std::lock_guard l(sm_);
      snprintf(b, sizeof b, "SET mod=%s low_cut=%d high_cut=%d freq=%.3f", mode_.c_str(), low_, high_, khz_ - offset_); }
    send(b);
}
void KiwiClient::sendAgc() {
    char b[120];
    { std::lock_guard l(sm_);
      snprintf(b, sizeof b, "SET agc=%d hang=0 thresh=-100 slope=6 decay=1000 manGain=%d", agc_ ? 1 : 0, gain_); }
    send(b);
}

void KiwiClient::handleMsg(const std::string& body) {
    if (trace) trace("< " + body.substr(0, 300));
    for (size_t i = 0; i < body.size();) {
        size_t e = std::min(body.find(' ', i), body.size());
        std::string pair = body.substr(i, e - i);
        i = e + 1;
        if (pair.empty()) continue;
        size_t q = pair.find('=');
        std::string name = pair.substr(0, q), val = q == pair.npos ? "" : unquote(pair.substr(q + 1));
        auto starts = [&](const char* p) { return name.rfind(p, 0) == 0; };
        if (name == "too_busy") throw End{KiwiEnd::Refused, cfg_.waterfall ? "no free waterfall channel." : "This Kiwi has no free channel for apps right now (limit " + val + ")."};
        if (name == "badp" && val != "0" && !val.empty()) {
            const char* m = val == "1" ? "Wrong password, or every free channel needs a password."
                          : val == "2" ? "The Kiwi is still starting up. Try again in a minute."
                          : val == "5" ? "This Kiwi doesn't allow a second connection from your IP address."
                          : val == "6" ? "The Kiwi is updating its database. Try again in a minute." : nullptr;
            throw End{KiwiEnd::Refused, m ? m : "The Kiwi refused the connection (code " + val + ")."};
        }
        if (name == "badp" || name == "audio_rate") authed_ = true;
        if (name == "down") throw End{KiwiEnd::Refused, "This Kiwi is down or being updated."};
        if (name == "redirect") throw End{KiwiEnd::Refused, "This Kiwi redirects to " + val + ". Use that address instead."};
        // Some Kiwis announce limits at login, so only use these to explain a disconnect soon after.
        if (starts("inactivity_timeout") || starts("ip_limit") || starts("kiwi_kick") || starts("tlimit")) {
            notice_ = name;
            noticeAt_ = Clock::now();
        }
        if (name == "version_maj") { std::lock_guard l(sm_); vmaj_ = val; }
        else if (name == "version_min") { std::lock_guard l(sm_); vmin_ = val; }
        else if (name == "freq_offset") {
            { std::lock_guard l(sm_); offset_ = atof(val.c_str()); }
            if (ready_) cfg_.waterfall ? sendView() : sendTuning();
        } else if (cfg_.waterfall) {
            if (name == "bandwidth" && atof(val.c_str()) > 0) { std::lock_guard l(sm_); bandHz_ = atof(val.c_str()); }
            else if (name == "zoom_cap" && atoi(val.c_str()) > 0) { std::lock_guard l(sm_); zoomCap_ = std::min(atoi(val.c_str()), kMaxZoom); }
            else if (name == "wf_cal") wfCal_ = (float)atof(val.c_str());
            else if (name == "wf_setup" && !ready_) {
                send("SET wf_comp=0");
                send("SET maxdb=-10 mindb=-110");
                send("SET interp=13");
                send("SET wf_speed=3");
                ready_ = true;
                sendView();
                if (!stop_) onReady();
            }
        } else if (name == "audio_rate") send("SET AR OK in=" + std::to_string(atoi(val.c_str())) + " out=44100");
        else if (name == "sample_rate" && atof(val.c_str()) > 0) {
            sampleRate = atof(val.c_str());
        }
        // Some Kiwis send the rate before the password check has finished; wait for both.
        if (!cfg_.waterfall && !ready_ && authed_ && sampleRate > 0) beginAudio();
    }
}

void KiwiClient::handleWf(const unsigned char* p, size_t n) {
    if (n < 14) return;
    auto u32 = [](const unsigned char* q) { return q[0] | q[1] << 8 | q[2] << 16 | (unsigned)q[3] << 24; };
    const unsigned bin = u32(p + 1), flags = u32(p + 5);
    if (flags & 0x10000) return;  // compressed; we asked for plain data
    p += 13;
    n -= 13;
    WaterfallRow r;
    {
        std::lock_guard l(sm_);
        r.spanKhz = bandHz_ / 1000 / (1 << (flags & 15));
        r.startKhz = offset_ + bandHz_ / 1000 * bin / (1024.0 * (1 << kMaxZoom));
    }
    r.db.resize(n);
    for (size_t i = 0; i < n; ++i) r.db[i] = p[i] - 255.f + wfCal_;
    if (!stop_) onWaterfall(std::move(r));
}

void KiwiClient::handleSnd(const unsigned char* p, size_t n) {
    static const short STEP[89] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
        107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
        876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
        4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
        22385, 24623, 27086, 29794, 32767};
    static const int ADJ[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
    if (n < 7) return;
    const unsigned flags = p[0], seq = p[1] | p[2] << 8 | p[3] << 16 | (unsigned)p[4] << 24;
    if (seq_ && seq != *seq_ + 1) ++seqGaps;
    seq_ = seq;
    rssi = 0.1f * (p[5] << 8 | p[6]) - 127.0f;
    adcOverload = (flags & 0x02) != 0;
    p += 7;
    n -= 7;
    std::vector<float> out;
    if (flags & 0x08) return;  // stereo/IQ: never requested
    if (flags & 0x10) {        // ADPCM: only if the Kiwi ignores compression=0
        out.reserve(n * 2);
        for (size_t i = 0; i < n * 2; ++i) {
            int c = (i & 1) ? p[i / 2] >> 4 : p[i / 2] & 15, s = STEP[adIndex_];
            int d = (s >> 3) + ((c & 1) ? s >> 2 : 0) + ((c & 2) ? s >> 1 : 0) + ((c & 4) ? s : 0);
            adIndex_ = std::clamp(adIndex_ + ADJ[c & 7], 0, 88);
            adPrev_ = std::clamp(adPrev_ + ((c & 8) ? -d : d), -32768, 32767);
            out.push_back(adPrev_ / 32768.f);
        }
    } else {
        const bool le = (flags & 0x80) != 0;
        out.reserve(n / 2);
        for (size_t i = 0; i + 1 < n; i += 2)
            out.push_back((short)(le ? p[i] | p[i + 1] << 8 : p[i] << 8 | p[i + 1]) / 32768.f);
    }
    if (sampleRate > 0 && !stop_) onAudio(out.data(), out.size(), sampleRate);
}

// Sends the once-a-second keepalive, and breaks a connection that has gone silent.
void KiwiClient::watchdog() {
    std::unique_lock l(wm_);
    while (!wcv_.wait_for(l, std::chrono::seconds(1), [&] { return done_; })) {
        send("SET keepalive");
        if (Clock::now() - Clock::time_point(Clock::duration(lastData_)) > std::chrono::seconds(heard_ ? 20 : 8)) {
            stalled_ = true;
            closeHandles();
            return;
        }
    }
}

void KiwiClient::session() {
    const std::string where = cfg_.addr.host + ":" + std::to_string(cfg_.addr.port);
    if (!cfg_.waterfall) onStatus("Connecting to " + where + " ...");
    auto netFail = [](const char* what) {
        DWORD e = GetLastError();
        const char* why = e == ERROR_WINHTTP_NAME_NOT_RESOLVED ? "that address wasn't found"
                        : e == ERROR_WINHTTP_TIMEOUT ? "it didn't answer in time"
                        : e == ERROR_WINHTTP_CANNOT_CONNECT ? "nothing is answering at that address" : nullptr;
        return End{KiwiEnd::Network, std::string(what) + ": " + (why ? why : "Windows error " + std::to_string(e))};
    };
    HINTERNET req;
    {
        std::lock_guard l(hm_);
        if (stop_) return;
        hs_ = WinHttpOpen(L"KiwiFreeDVFeeder/2.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
        if (!hs_) throw netFail("Couldn't start networking");
        WinHttpSetTimeouts(hs_, 10000, 10000, 10000, 30000);
        hc_ = WinHttpConnect(hs_, widen(cfg_.addr.host).c_str(), (INTERNET_PORT)cfg_.addr.port, 0);
        if (!hc_) throw netFail("Couldn't connect");
        long long ts = cfg_.timestamp ? cfg_.timestamp : std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count() & 0x7FFFFFFF;
        // This is the address form for external apps. Don't switch to the web page's "/ws/kiwi/..." form:
        // owners use the difference to limit apps, and we respect that.
        hr_ = WinHttpOpenRequest(hc_, L"GET", (L"/" + std::to_wstring(ts) + (cfg_.waterfall ? L"/W/F" : L"/SND")).c_str(), nullptr, nullptr, nullptr,
                                 cfg_.addr.secure ? WINHTTP_FLAG_SECURE : 0);
        if (!hr_ || !WinHttpSetOption(hr_, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) throw netFail("Couldn't connect");
        req = hr_;
    }
    if (!WinHttpSendRequest(req, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(req, nullptr))
        throw netFail("Couldn't connect");
    DWORD code = 0, len = sizeof code;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &len, nullptr);
    if (code != 101)
        throw End{KiwiEnd::Refused, "That address answered, but not as a KiwiSDR (HTTP " + std::to_string(code) + ")."};
    HINTERNET ws;
    {
        std::lock_guard l(hm_);
        if (stop_) return;
        ws = ws_ = WinHttpWebSocketCompleteUpgrade(req, 0);
        if (!ws) throw netFail("Couldn't open the audio stream");
    }
    std::string auth = "SET auth t=kiwi p=" + quote(cfg_.password);
    if (!cfg_.tlimitPassword.empty())
        auth = "SET auth t=kiwi p=" + (cfg_.password.empty() ? "#" : quote(cfg_.password)) + " ipl=" + quote(cfg_.tlimitPassword);
    send(auth);
    if (!cfg_.waterfall) onStatus("Connected, waiting for the Kiwi ...");
    lastData_ = Clock::now().time_since_epoch().count();
    struct Dog {  // stops and joins the watchdog however we leave
        KiwiClient& c;
        std::thread t;
        explicit Dog(KiwiClient& k) : c(k), t([&k] { k.watchdog(); }) {}
        ~Dog() { { std::lock_guard l(c.wm_); c.done_ = true; } c.wcv_.notify_all(); t.join(); }
    } dog(*this);
    std::vector<unsigned char> msg, buf(65536);
    while (!stop_) {
        DWORD n = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
        DWORD e = WinHttpWebSocketReceive(ws, buf.data(), (DWORD)buf.size(), &n, &type);
        if (stop_) return;
        if (stalled_ && !heard_)
            throw End{KiwiEnd::Silent, "This Kiwi isn't accepting apps right now. Its owner limits how many can connect; try another one."};
        if (stalled_) throw End{KiwiEnd::Network, "No data from the Kiwi for 20 seconds."};
        if (e != NO_ERROR) throw End{KiwiEnd::Network, "Connection lost (Windows error " + std::to_string(e) + ")."};
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) throw End{KiwiEnd::Network, "The Kiwi closed the connection."};
        lastData_ = Clock::now().time_since_epoch().count();
        heard_ = true;
        msg.insert(msg.end(), buf.begin(), buf.begin() + n);
        if (type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
            if (msg.size() > 4'000'000) throw End{KiwiEnd::Refused, "The server sent something that isn't Kiwi audio."};
            continue;
        }
        if (msg.size() > 4 && !memcmp(msg.data(), "MSG", 3)) handleMsg(std::string(msg.begin() + 4, msg.end()));
        else if (msg.size() > 3 && !memcmp(msg.data(), "SND", 3)) handleSnd(msg.data() + 3, msg.size() - 3);
        else if (cfg_.waterfall && msg.size() > 3 && !memcmp(msg.data(), "W/F", 3)) handleWf(msg.data() + 3, msg.size() - 3);
        msg.clear();
    }
}

void KiwiClient::run() {
    End end{KiwiEnd::Network, "The connection ended."};
    try { session(); }
    catch (const End& e) { end = e; }
    catch (const std::exception& e) { end = {KiwiEnd::Refused, std::string("Unexpected error: ") + e.what()}; }
    ready_ = false;
    closeHandles();
    if (stop_) return;
    if (end.kind == KiwiEnd::Network && !notice_.empty() && Clock::now() - noticeAt_ < std::chrono::seconds(15)) {
        end = {KiwiEnd::Limit, notice_.rfind("ip_limit", 0) == 0 ? "You've reached this Kiwi's time limit for your IP address."
                             : notice_.rfind("kiwi_kick", 0) == 0 ? "The Kiwi's owner disconnected this channel."
                                                                  : "The Kiwi's time limit was reached."};
    }
    onClosed(end.kind, end.text);
}
