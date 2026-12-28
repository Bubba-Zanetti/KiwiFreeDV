// Public KiwiSDR list. Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#pragma once
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct KiwiRx {
    std::wstring name, loc, url;
    int users = 0, usersMax = 0, snr = 0, appSlots = 0;  // appSlots: how many non-browser apps the owner allows
    double loHz = 0, hiHz = 30e6;
    std::optional<std::pair<double, double>> latlon;
};
std::wstring widen(const std::string& utf8);
std::string narrow(const std::wstring& w);
std::vector<KiwiRx> parseKiwiList(const std::string& js);
std::vector<KiwiRx> fetchKiwiList();  // throws std::runtime_error
// Centre of a Maidenhead square of 4, 6 or 8 characters (e.g. IO91wm), or nothing if it isn't one.
std::optional<std::pair<double, double>> gridToLatLon(std::string grid);
double distanceKm(std::pair<double, double> a, std::pair<double, double> b);
