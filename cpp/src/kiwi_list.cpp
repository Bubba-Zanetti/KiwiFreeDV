// Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#include "kiwi_list.h"
#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <stdexcept>

std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
std::string narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

// Reads the quoted string starting at s[i]; leaves i after the closing quote.
static std::string quoted(const std::string& s, size_t& i) {
    std::string o;
    for (++i; i < s.size() && s[i] != '"'; ++i) {
        if (s[i] != '\\' || i + 1 >= s.size()) { o += s[i]; continue; }
        char c = s[++i];
        if (c == 'u' && i + 4 < s.size()) {
            o += narrow(std::wstring(1, (wchar_t)strtoul(s.substr(i + 1, 4).c_str(), nullptr, 16)));
            i += 4;
        } else o += (c == 'n' || c == 't' || c == 'r') ? ' ' : c;
    }
    ++i;
    return o;
}

// The file is a flat array of objects whose values are all strings, with a trailing comma.
std::vector<KiwiRx> parseKiwiList(const std::string& js) {
    size_t i = js.find("=");
    i = i == js.npos ? js.npos : js.find('[', i);
    if (i == js.npos) throw std::runtime_error("The receiver list wasn't in the expected format.");
    std::vector<KiwiRx> out;
    std::map<std::string, std::string> f;
    std::string key;
    bool isValue = false;
    while (i < js.size()) {
        char c = js[i];
        if (c == '"') {
            std::string s = quoted(js, i);
            if (isValue) f[key] = s; else key = s;
            continue;
        }
        if (c == ':') isValue = true;
        else if (c == ',') isValue = false;
        else if (c == '{') { f.clear(); isValue = false; }
        else if (c == '}') {
            if (!f["url"].empty() && f["offline"] != "yes") {
                KiwiRx r;
                r.name = widen(f["name"]);
                r.loc = widen(f["loc"]);
                r.url = widen(f["url"]);
                r.users = atoi(f["users"].c_str());
                r.usersMax = atoi(f["users_max"].c_str());
                r.snr = atoi(f["snr"].c_str());
                r.appSlots = f.count("ext_api") ? atoi(f["ext_api"].c_str()) : r.usersMax;
                double a, b;
                if (sscanf_s(f["bands"].c_str(), "%lf-%lf", &a, &b) == 2) { r.loHz = a; r.hiHz = b; }
                if (sscanf_s(f["gps"].c_str(), " (%lf , %lf", &a, &b) == 2) r.latlon = {a, b};
                out.push_back(std::move(r));
            }
            f.clear();
        }
        ++i;
    }
    return out;
}

std::vector<KiwiRx> fetchKiwiList() {
    struct H { HINTERNET h; ~H() { if (h) WinHttpCloseHandle(h); } };
    auto fail = [](const char* m) { return std::runtime_error(std::string(m) + " You can still type a Kiwi's address."); };
    H s{WinHttpOpen(L"KiwiFreeDVFeeder/2.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0)};
    WinHttpSetTimeouts(s.h, 15000, 15000, 15000, 15000);
    H c{WinHttpConnect(s.h, L"rx.linkfanel.net", 80, 0)};
    H r{c.h ? WinHttpOpenRequest(c.h, L"GET", L"/kiwisdr_com.js", nullptr, nullptr, nullptr, 0) : nullptr};
    DWORD code = 0, len = sizeof code;
    if (!r.h || !WinHttpSendRequest(r.h, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(r.h, nullptr) ||
        !WinHttpQueryHeaders(r.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &len, nullptr) || code != 200)
        throw fail("Couldn't download the public Kiwi list.");
    std::string body;
    char buf[16384];
    for (DWORD n = 0;;) {
        if (!WinHttpReadData(r.h, buf, sizeof buf, &n)) throw fail("The public Kiwi list download was cut off.");
        if (!n) break;
        body.append(buf, n);
        if (body.size() > 20'000'000) throw fail("The public Kiwi list was unexpectedly large.");
    }
    return parseKiwiList(body);
}

std::optional<std::pair<double, double>> gridToLatLon(std::string g) {
    std::erase_if(g, [](char c) { return c == ' '; });
    if (g.size() != 4 && g.size() != 6 && g.size() != 8) return {};
    double lon = -180, lat = -90, w = 360, h = 180;
    for (size_t i = 0; i < g.size(); i += 2) {
        const bool digits = i == 2 || i == 6;
        const int n = digits ? 10 : i == 0 ? 18 : 24;
        const int a = toupper((unsigned char)g[i]) - (digits ? '0' : 'A');
        const int b = toupper((unsigned char)g[i + 1]) - (digits ? '0' : 'A');
        if (a < 0 || a >= n || b < 0 || b >= n) return {};
        w /= n;
        h /= n;
        lon += a * w;
        lat += b * h;
    }
    return std::pair{lat + h / 2, lon + w / 2};
}

double distanceKm(std::pair<double, double> a, std::pair<double, double> b) {
    const double d = std::numbers::pi / 180;
    double s1 = std::sin((b.first - a.first) * d / 2), s2 = std::sin((b.second - a.second) * d / 2);
    double h = s1 * s1 + std::cos(a.first * d) * std::cos(b.first * d) * s2 * s2;
    return 6371.0 * 2 * std::asin(std::min(1.0, std::sqrt(h)));
}
