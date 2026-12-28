// Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#include "recording.h"
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>

std::wstring recordingName(const RecordingInfo& i) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t b[120];
    _snwprintf_s(b, _TRUNCATE, L"%04d-%02d-%02d %02d%02d%02d %.3f kHz %s%s.wav", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
                 t.wSecond, i.khz, i.lsb ? L"LSB" : L"USB", i.rade == 1 ? L" RADE V1" : i.rade == 2 ? L" RADE V2" : L"");
    return b;
}

RecordingInfo parseRecordingName(const std::wstring& path) {
    const std::wstring n = path.substr(path.find_last_of(L"\\/") + 1);
    RecordingInfo r;
    wchar_t side[4]{};
    double khz = 0;
    if (swscanf_s(n.c_str(), L"%*d-%*d-%*d %*d %lf kHz %3ls", &khz, side, (unsigned)std::size(side)) == 2 && khz > 0 && khz <= 32000) {
        r.khz = khz;
        r.lsb = !wcscmp(side, L"LSB");
    }
    r.rade = n.find(L"RADE V1") != n.npos ? 1 : n.find(L"RADE V2") != n.npos ? 2 : 0;
    return r;
}

void Recorder::start(const std::wstring& path) {
    stop();
    std::lock_guard l(m_);
    path_ = path;
    samples_ = headerAt_ = 0;
    seconds_ = 0;
    rate_ = 0;
    error_.clear();
    active_ = true;
}

void Recorder::header() {
    const uint32_t n = (uint32_t)std::min<unsigned long long>(samples_ * 2, 0xFFFFFF00u);
    const uint32_t h[11] = {0x46464952, 36 + n, 0x45564157, 0x20746d66, 16, 0x10001, (uint32_t)rate_, (uint32_t)rate_ * 2, 0x100002, 0x61746164, n};
    _fseeki64(f_, 0, SEEK_SET);
    fwrite(h, 4, 11, f_);
    _fseeki64(f_, 0, SEEK_END);
}

void Recorder::feed(const float* x, size_t n, double rate) {
    if (!active_ || !n || rate <= 0) return;
    std::lock_guard l(m_);
    if (!active_) return;
    if (!f_) {
        rate_ = (int)std::lround(rate);
        if (_wfopen_s(&f_, path_.c_str(), L"wb")) {
            f_ = nullptr;
            error_ = "the file couldn't be created";
            active_ = false;
            return;
        }
        header();
    }
    tmp_.resize(n);
    for (size_t i = 0; i < n; ++i) tmp_[i] = (short)std::clamp(std::lround(x[i] * 32768.f), -32768L, 32767L);
    bool ok = fwrite(tmp_.data(), 2, n, f_) == n;
    samples_ += n;
    seconds_ = double(samples_) / rate_;
    if (samples_ - headerAt_ > (unsigned)rate_ * 2) {  // so the file is usable even if the PC stops suddenly
        headerAt_ = samples_;
        header();
        ok = ok && !fflush(f_);
    }
    if (!ok || ferror(f_)) {
        fclose(f_);
        f_ = nullptr;
        error_ = "the file couldn't be written (is the disk full?)";
        active_ = false;
    }
}

std::wstring Recorder::stop() {
    std::lock_guard l(m_);
    active_ = false;
    if (!f_) return L"";
    header();
    fclose(f_);
    f_ = nullptr;
    return path_;
}

std::string Recorder::error() {
    std::lock_guard l(m_);
    return error_;
}

WavAudio readWav(const std::wstring& path) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb")) throw std::runtime_error("The file couldn't be opened.");
    struct Closer { FILE* f; ~Closer() { fclose(f); } } closer{f};
    auto bad = [] { return std::runtime_error("This isn't a 16-bit WAV recording."); };
    char tag[4];
    uint32_t size = 0;
    if (fread(tag, 1, 4, f) != 4 || memcmp(tag, "RIFF", 4) || fread(&size, 4, 1, f) != 1 || fread(tag, 1, 4, f) != 4 || memcmp(tag, "WAVE", 4)) throw bad();
    unsigned channels = 0;
    WavAudio a;
    while (fread(tag, 1, 4, f) == 4 && fread(&size, 4, 1, f) == 1) {
        if (!memcmp(tag, "fmt ", 4)) {
            unsigned char b[16];
            if (size < 16 || fread(b, 1, 16, f) != 16) throw bad();
            const unsigned format = b[0] | b[1] << 8, bits = b[14] | b[15] << 8;
            channels = b[2] | b[3] << 8;
            a.rate = int(b[4] | b[5] << 8 | b[6] << 16 | (unsigned)b[7] << 24);
            if ((format != 1 && format != 0xFFFE) || bits != 16 || channels < 1 || channels > 8) throw bad();
            if (a.rate < 8000 || a.rate > 192000) throw std::runtime_error("The recording's sample rate must be 8000 Hz or more.");
            _fseeki64(f, (long long)(size - 16) + (size & 1), SEEK_CUR);
        } else if (!memcmp(tag, "data", 4)) {
            if (!channels) throw bad();
            // Trust the file's real length over the header, which is wrong if recording was cut short.
            const long long at = _ftelli64(f);
            _fseeki64(f, 0, SEEK_END);
            const long long left = _ftelli64(f) - at;
            _fseeki64(f, at, SEEK_SET);
            const size_t frames = size_t(std::min<long long>(size ? size : left, left) / (2 * channels));
            if (frames > size_t(a.rate) * 4 * 3600) throw std::runtime_error("The recording is longer than 4 hours.");
            std::vector<short> b(size_t(4096) * channels);
            a.samples.reserve(frames);
            while (a.samples.size() < frames) {
                const size_t got = fread(b.data(), 2 * channels, std::min<size_t>(4096, frames - a.samples.size()), f);
                if (!got) break;
                for (size_t i = 0; i < got; ++i) a.samples.push_back(b[i * channels] / 32768.f);
            }
            break;
        } else if (_fseeki64(f, (long long)size + (size & 1), SEEK_CUR)) break;
    }
    if (a.samples.empty()) throw std::runtime_error("The recording is empty.");
    return a;
}

WavPlayer::WavPlayer(WavAudio a, std::function<void(const float*, size_t, double)> onAudio, std::function<void()> onEnd)
    : a_(std::move(a)), onAudio_(std::move(onAudio)), onEnd_(std::move(onEnd)), th_(&WavPlayer::run, this) {}

WavPlayer::~WavPlayer() {
    stop_ = true;
    th_.join();
}

void WavPlayer::run() {
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    const size_t block = size_t(a_.rate) / 25;  // 40 ms, about what a Kiwi sends at a time
    const std::vector<float> silence(block);
    // Two seconds of silence at the end let the decoder and sound buffer play out.
    const size_t end = a_.samples.size(), total = end + size_t(a_.rate) * 2;
    for (size_t p = 0; p < total && !stop_;) {
        const size_t due = size_t(std::chrono::duration<double>(Clock::now() - t0).count() * a_.rate);
        while (p <= due && p < total && !stop_) {
            const size_t n = p < end ? std::min(block, end - p) : block;
            onAudio_(p < end ? &a_.samples[p] : silence.data(), n, a_.rate);
            p += n;
            pos_ = std::min(p, end);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!stop_) onEnd_();
}
