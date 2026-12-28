// WASAPI output. Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "dsp.h"

struct OutputDevice { std::wstring id, name; };
std::wstring defaultOutputId();  // Windows' default output device, or empty
std::vector<OutputDevice> listOutputDevices();  // VoiceMeeter inputs first, AUX at the top

// Plays a Pipeline on one device in shared mode at 48 kHz; Windows converts if the device differs.
class AudioOutput {
public:
    static constexpr int kRate = 48000;
    // Throws std::runtime_error if the device can't be opened. onFail is called (from the
    // audio thread) if the device disappears later.
    AudioOutput(std::shared_ptr<Pipeline> p, const std::wstring& id, std::function<void(std::string)> onFail);
    ~AudioOutput();
private:
    void run(std::wstring id);
    std::shared_ptr<Pipeline> pipe_;
    std::function<void(std::string)> onFail_;
    void *ready_, *stop_;
    std::string openError_;
    std::thread th_;
};
