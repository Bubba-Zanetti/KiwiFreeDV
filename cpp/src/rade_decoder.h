// RADE V1 and V2 receive using FreeDV's librade.dll (BSD-2-Clause, github.com/freedv/rade_c).
// Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#pragma once
#include <atomic>
#include <deque>
#include <string>
#include <vector>
#include "dsp.h"

class RadeDecoder {
public:
    static constexpr double kSpeechRate = 16000;
    explicit RadeDecoder(int version = 2);  // RADE version, 1 or 2; throws std::runtime_error if librade.dll is missing or incompatible
    ~RadeDecoder();
    RadeDecoder(const RadeDecoder&) = delete;
    RadeDecoder& operator=(const RadeDecoder&) = delete;
    // Takes receiver audio, returns the same duration of 16 kHz speech (silence when not decoding).
    const std::vector<float>& process(const float* x, size_t n, double inRate);

    const int version;
    std::atomic<bool> sync{false};
    std::atomic<float> snrDb{0}, offsetHz{0};
    std::atomic<int> mistune{0};        // V2 only. +1: signal too high in audio pitch, -1: too low, 0: unknown/fine
    std::atomic<float> shiftHz{0};      // automatic correction in use; offsetHz includes it
    std::atomic<bool> autoFreq{true};   // V2: follow the hint; when off, only signals within about 31 Hz lock
    std::atomic<bool> restart{false};   // set after retuning: forget the correction and start afresh
    std::atomic<unsigned> frames{0};    // decoded 10 ms speech frames
    SpeechMeter speech;                 // level of the decoded speech, which follows the sender's microphone level
private:
    void openModem();
    void reopenModem();
    void stepShift(int direction);
    double phase_ = 0;
    struct rade* r_ = nullptr;
    struct rade_speech_dec* s_ = nullptr;
    StreamResampler res_{0.3};
    double inRate_ = 0, owed_ = 0;
    SlowLeveler level_{0.25};  // the level RADE expects; its own AGC does the rest
    std::vector<float> tmp_, modem_, feat_, eoo_, out_;
    std::deque<float> speech_;
    bool playing_ = false;
};
