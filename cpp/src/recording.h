// Records the receiver's audio before decoding, and plays it back later as if it came from a receiver.
// Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#pragma once
#include <atomic>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// What a recording's file name says about it, so playback can show the right adjustment.
struct RecordingInfo {
    double khz = 0;  // 0 if the name doesn't say
    bool lsb = false;
    int rade = 0;    // 1 or 2, or 0 if it wasn't being decoded here
};
std::wstring recordingName(const RecordingInfo& i);  // starts with the date and time
RecordingInfo parseRecordingName(const std::wstring& path);

// Writes 16-bit mono WAV at the receiver's own rate, which is exactly what the receiver sent.
class Recorder {
public:
    ~Recorder() { stop(); }
    void start(const std::wstring& path);  // the file is made when the first audio arrives
    void feed(const float* x, size_t n, double rate);  // network thread
    // Finishes the file. Returns its path, or an empty string if nothing was recorded.
    std::wstring stop();
    bool active() const { return active_; }
    double seconds() const { return seconds_; }
    std::string error();  // why recording stopped by itself, if it did
private:
    void header();
    std::mutex m_;  // guards everything below
    std::wstring path_;
    FILE* f_ = nullptr;
    int rate_ = 0;
    unsigned long long samples_ = 0, headerAt_ = 0;
    std::vector<short> tmp_;
    std::string error_;
    std::atomic<bool> active_{false};
    std::atomic<double> seconds_{0};
};

struct WavAudio {
    int rate = 0;
    std::vector<float> samples;  // the first channel
    double seconds() const { return rate ? double(samples.size()) / rate : 0; }
};
WavAudio readWav(const std::wstring& path);  // 16-bit PCM; throws std::runtime_error

// Hands out a recording at the speed it was made. Callbacks come from its own thread.
class WavPlayer {
public:
    WavPlayer(WavAudio a, std::function<void(const float*, size_t, double)> onAudio, std::function<void()> onEnd);
    ~WavPlayer();
    int rate() const { return a_.rate; }
    double length() const { return a_.seconds(); }
    double position() const { return double(pos_) / a_.rate; }
private:
    void run();
    WavAudio a_;
    std::function<void(const float*, size_t, double)> onAudio_;
    std::function<void()> onEnd_;
    std::atomic<size_t> pos_{0};
    std::atomic<bool> stop_{false};
    std::thread th_;
};
