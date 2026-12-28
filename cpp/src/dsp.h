// Resampler, FIFO and clock-drift control. Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

// Arbitrary-ratio streaming resampler (Kaiser-windowed sinc).
class StreamResampler {
public:
    // cutoff is in cycles per input sample; lower it when reducing the rate.
    explicit StreamResampler(double cutoff = 0.45);
    void reset();
    // ratio = output rate / input rate; it may change slightly between blocks.
    void process(const float* x, size_t n, double ratio, std::vector<float>& out);
private:
    static constexpr int N = 24, P = 1024;  // half taps, phases
    std::vector<double> tab_, buf_;
    double t_ = 0;
};

// Brings audio to a steady RMS level over about 2 s, so Kiwi AGC can stay off. Slow enough not to
// disturb a digital signal.
class SlowLeveler {
public:
    explicit SlowLeveler(double targetRms) : target_(targetRms) {}
    void process(std::vector<float>& x, double rate);
private:
    double target_, power_ = 0;
};

// Loudness of speech: the average counts only the parts where someone is talking, so pauses don't lower it.
class SpeechMeter {
public:
    void reset();
    void frame(const float* x, size_t n);  // 10 ms
    std::atomic<float> nowDb{-120.f}, averageDb{-120.f}, peakDb{-120.f};
    std::atomic<unsigned> talking{0};      // frames counted in the average
private:
    double now_ = 0, avg_ = 0, loud_ = 0;
    float peak_ = 0;
};

// PI controller that trims the resampling ratio to hold the FIFO near its target.
class DriftController {
public:
    explicit DriftController(double target) : target_(target) {}
    double average() const { return avg_; }
    void reset() { started_ = false; integ_ = 0; }
    double update(double fill, double dt);
private:
    double target_, avg_ = 0, integ_ = 0;
    bool started_ = false;
};

// Kiwi audio in (network thread) -> resample -> FIFO -> audio thread.
class Pipeline {
public:
    Pipeline(double outRate, int targetMs, double gainDb);
    void setGainDb(double db);
    void feed(const float* x, size_t n, double inRate);
    void pull(float* out, size_t n);  // pads with silence when short
    double outRate() const { return outRate_; }
    double bufferMs();
    std::atomic<float> peakDb{-120.f}, driftPpm{0.f};
    std::atomic<unsigned> gaps{0}, overflows{0}, trims{0};  // trims: times a backlog was dropped
private:
    double outRate_;
    size_t target_;
    std::atomic<double> gain_;
    double inRate_ = 0;       // feed thread only
    StreamResampler res_;     // feed thread only
    DriftController drift_;   // feed thread only
    std::vector<float> tmp_;  // feed thread only
    std::mutex m_;            // guards everything below
    std::vector<float> ring_;
    size_t r_ = 0, n_ = 0;
    bool prebuffering_ = true;
};
