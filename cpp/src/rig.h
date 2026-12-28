// Reads, and if asked sets, a transceiver's frequency and sideband by TCI or CAT. Part of KiwiSDR FreeDV, GPL-2.0-or-later.
// It never keys the transmitter: there is no code here that could.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct RigModel { unsigned id; std::string name; };
std::vector<RigModel> rigModels();        // what Hamlib supports, by name; empty if FreeDV's libhamlib-4.dll isn't there
std::vector<std::wstring> serialPorts();  // COM ports on this PC

// 0 for upper sideband, 1 for lower, -1 if a mode's name says neither (CW, FM ...). Knows USB, PKTUSB, digu, rad2u and the like.
int sidebandOf(const std::string& mode);
std::string otherSideband(const std::string& mode);  // the same kind of mode on the other sideband

class RigLink : public std::enable_shared_from_this<RigLink> {
public:
    struct Config {
        bool tci = false;
        std::string address;  // TCI: host:port. CAT: a COM port, or host:port
        unsigned model = 0;   // CAT: Hamlib's number for the rig
        int baud = 0;         // CAT: 0 for the rig's usual speed
    };
    struct State {
        long long hz = 0;
        std::string mode;
        bool operator==(const State&) const = default;
    };
    // Both come from the link's own thread, and neither comes after stop().
    std::function<void(State)> onState;                // the rig was tuned, or has just been connected
    std::function<void(bool, std::string)> onStatus;   // connected or not, and a description

    explicit RigLink(Config c) : cfg_(std::move(c)) {}
    void start();
    void stop();
    void tune(long long hz, int sideband);  // ignored while the rig is transmitting, if it says so
private:
    using Clock = std::chrono::steady_clock;
    struct Want { long long hz; int sideband; };
    void run();
    void runTci();
    void runCat();
    void report(const State& s);
    bool rest(int ms);  // false when it's time to stop
    void sendTci(const std::string& s);
    void tciCommand(const std::string& c);
    void closeTci();

    Config cfg_;
    std::atomic<bool> stop_{false};
    std::mutex m_;  // guards what follows
    std::condition_variable cv_;
    std::optional<Want> want_;
    State last_;                  // as reported
    std::optional<Want> asked_;   // reports that disagree are late ones, until askedAt_ is a second ago
    Clock::time_point askedAt_{};
    std::mutex hm_;  // guards the WinHTTP handles
    void *hs_ = nullptr, *hc_ = nullptr, *hr_ = nullptr, *ws_ = nullptr;
    State tci_;  // link thread only, as are the next three
    std::string device_;
    bool ready_ = false, linked_ = false;
    std::atomic<bool> transmitting_{false};
};
