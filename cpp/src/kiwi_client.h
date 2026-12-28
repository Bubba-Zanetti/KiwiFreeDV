// Minimal KiwiSDR audio (SND) client over WinHTTP WebSockets. GPL-2.0-or-later.
// The protocol follows the kiwiclient project by jks-prv and contributors
// (https://github.com/jks-prv/kiwiclient, GPL-2.0).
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

struct KiwiAddress {
    std::string host;
    int port = 8073;
    bool secure = false;
    std::optional<double> freqKhz;
    std::string mode;  // empty if the link had none
};
KiwiAddress parseKiwiAddress(std::string text);  // throws std::runtime_error

// Only Network may reconnect by itself. Silent: the Kiwi accepted the connection but sent nothing,
// which is how it turns away apps beyond the number its owner allows (the "ext_api" setting).
enum class KiwiEnd { Network, Refused, Limit, Silent };

struct WaterfallRow {
    double startKhz = 0, spanKhz = 0;
    std::vector<float> db;  // dBm per bin
};

class KiwiClient : public std::enable_shared_from_this<KiwiClient> {
public:
    struct Config {
        KiwiAddress addr;
        std::string password, tlimitPassword, ident = "FreeDV monitor";
        bool waterfall = false;    // false: audio stream, true: waterfall stream
        long long timestamp = 0;   // give both streams the same value and the Kiwi pairs them
    };
    // All callbacks come from the client's own thread, and none come after stop().
    std::function<void(const float*, size_t, double)> onAudio;
    std::function<void(WaterfallRow)> onWaterfall;
    std::function<void()> onReady;  // the stream has been set up
    std::function<void(std::string)> onStatus;
    std::function<void(KiwiEnd, std::string)> onClosed;

    explicit KiwiClient(Config c) : cfg_(std::move(c)) {}
    void start();
    void stop();
    void tune(double khz, const std::string& mode, int lowHz, int highHz);
    void setAgc(bool on, int manualGain);
    void setView(int zoom, double centreKhz);  // waterfall: span is the full band / 2^zoom
    static constexpr int kMaxZoom = 14;     // the protocol's scale; many Kiwis stop at 11

    std::atomic<double> sampleRate{0};
    std::atomic<float> rssi{-999.f};
    std::atomic<bool> adcOverload{false};
    std::atomic<unsigned> seqGaps{0};
    std::string version();
    std::function<void(const std::string&)> trace;  // optional: every MSG and SET line
private:
    using Clock = std::chrono::steady_clock;
    struct End { KiwiEnd kind; std::string text; };
    void run();
    void session();
    void watchdog();
    void send(const std::string& s);
    void sendTuning();
    void sendAgc();
    void sendView();
    void beginAudio();
    void handleWf(const unsigned char* p, size_t n);
    void handleMsg(const std::string& body);
    void handleSnd(const unsigned char* p, size_t n);
    void closeHandles();

    Config cfg_;
    std::atomic<bool> stop_{false}, ready_{false}, stalled_{false}, heard_{false};
    std::mutex hm_;  // guards the WinHTTP handles and serialises sends
    void *hs_ = nullptr, *hc_ = nullptr, *hr_ = nullptr, *ws_ = nullptr;
    std::mutex sm_;  // guards the settings and version below
    double khz_ = 7177, offset_ = 0;
    std::string mode_ = "usb", vmaj_, vmin_;
    int low_ = 50, high_ = 3000, gain_ = 50;
    bool agc_ = false;
    int zoom_ = 11, zoomCap_ = 11;
    double viewKhz_ = 7178.5, bandHz_ = 30e6;
    float wfCal_ = -13;
    bool authed_ = false;  // client thread only
    std::atomic<Clock::rep> lastData_{0};
    std::string notice_;  // last limit notice (client thread only)
    Clock::time_point noticeAt_{};
    std::optional<unsigned> seq_;
    int adIndex_ = 0, adPrev_ = 0;  // IMA ADPCM state
    std::mutex wm_;
    std::condition_variable wcv_;
    bool done_ = false;
};
