// Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#include "rade_decoder.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

// Declarations from rade_api.h / rade_speech.h, API 2.5.
struct RADE_COMP { float real, imag; };
namespace {
constexpr int MODE_V2 = 0x10, C_ENC = 1, C_DEC = 2, QUIET = 8, MODEM_RATE = 8000, NB_FEAT = 36, SPEECH_FRAME = 160;
struct Api {
    void(__stdcall* initialize)();
    int(__stdcall* version)();
    int(__stdcall* version_minor)();
    rade*(__stdcall* open)(char*, int);
    void(__stdcall* close)(rade*);
    int(__stdcall* nin)(rade*);
    int(__stdcall* nin_max)(rade*);
    int(__stdcall* n_features)(rade*);
    int(__stdcall* rx)(rade*, float*, int*, float*, RADE_COMP*);
    int(__stdcall* sync)(rade*);
    float(__stdcall* freq_offset)(rade*);
    float(__stdcall* snr)(rade*);
    int(__stdcall* mistune)(rade*);
    rade_speech_dec*(__stdcall* sd_open)();
    void(__stdcall* sd_close)(rade_speech_dec*);
    void(__stdcall* sd_reset)(rade_speech_dec*);
    void(__stdcall* sd_frame)(rade_speech_dec*, const float*, float*);
};

HMODULE findDll() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring dir(p);
    dir.resize(dir.rfind(L'\\') + 1);
    // Full paths only, so no other folder can slip in a different librade.dll.
    if (HMODULE h = LoadLibraryExW((dir + L"librade.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)) return h;
    wchar_t pf[MAX_PATH];
    if (!GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH)) return nullptr;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((std::wstring(pf) + L"\\FreeDV*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    HMODULE h = nullptr;
    do h = LoadLibraryExW((std::wstring(pf) + L"\\" + fd.cFileName + L"\\bin\\librade.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    while (!h && FindNextFileW(f, &fd));
    FindClose(f);
    return h;
}

const Api& api() {
    static const Api a = [] {
        HMODULE h = findDll();
        if (!h) throw std::runtime_error("RADE decoding needs librade.dll, which comes with FreeDV 3.0. "
                                         "Install FreeDV, or put librade.dll next to this program.");
        Api x{};
        auto get = [&](auto& fn, const char* n) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(reinterpret_cast<void*>(GetProcAddress(h, n)));
            if (!fn) throw std::runtime_error(std::string("This librade.dll is too old or too new (no ") + n + ").");
        };
        get(x.version, "rade_version");
        get(x.version_minor, "rade_version_minor");
        if (x.version() != 2 || x.version_minor() < 5)
            throw std::runtime_error("This librade.dll has version " + std::to_string(x.version()) + "." +
                                     std::to_string(x.version_minor()) + "; this program needs 2.5 or a later 2.x.");
        get(x.initialize, "rade_initialize");
        get(x.open, "rade_open");
        get(x.close, "rade_close");
        get(x.nin, "rade_nin");
        get(x.nin_max, "rade_nin_max");
        get(x.n_features, "rade_n_features_in_out");
        get(x.rx, "rade_rx");
        get(x.sync, "rade_sync");
        get(x.freq_offset, "rade_freq_offset");
        get(x.snr, "rade_snrdB_3k_est");
        get(x.mistune, "rade_mistune");
        get(x.sd_open, "rade_speech_dec_open");
        get(x.sd_close, "rade_speech_dec_close");
        get(x.sd_reset, "rade_speech_dec_reset");
        get(x.sd_frame, "rade_speech_dec_frame");
        x.initialize();
        return x;
    }();
    return a;
}
}  // namespace

void RadeDecoder::openModem() {
    char none[] = "";
    r_ = api().open(none, (version == 2 ? MODE_V2 : 0) | C_ENC | C_DEC | QUIET);
}

// Starts the modem afresh, so evidence gathered at the old frequency isn't counted again.
void RadeDecoder::reopenModem() {
    rade* old = r_;
    openModem();
    if (r_) api().close(old); else r_ = old;
}

// RADE V2 locks only within about 31 Hz, but can tell which way a signal is off up to about 94 Hz.
// V1 has no hint and needs none: it finds signals within about 50 Hz by itself.
// Follow that hint in 50 Hz steps. A wrong step corrects itself, as the hint then points back.
void RadeDecoder::stepShift(int direction) {
    float s = shiftHz + 50.f * direction;
    shiftHz = std::abs(s) > 200 ? 0.f : s;
    reopenModem();
}

RadeDecoder::RadeDecoder(int v) : version(v) {
    const Api& a = api();
    openModem();
    s_ = r_ ? a.sd_open() : nullptr;
    if (!s_) {
        if (r_) a.close(r_);
        throw std::runtime_error("Couldn't start the RADE decoder.");
    }
    feat_.resize(a.n_features(r_));
    eoo_.resize(4096);
}

RadeDecoder::~RadeDecoder() {
    api().sd_close(s_);
    api().close(r_);
}

const std::vector<float>& RadeDecoder::process(const float* x, size_t n, double inRate) {
    const Api& a = api();
    if (std::abs(inRate - inRate_) > 1.0) {
        res_ = StreamResampler(std::min(0.45, 3600.0 / inRate));  // keep only what fits in 8 kHz audio
        inRate_ = inRate;
    }
    res_.process(x, n, MODEM_RATE / inRate_, tmp_);
    level_.process(tmp_, MODEM_RATE);
    modem_.insert(modem_.end(), tmp_.begin(), tmp_.end());

    if (restart.exchange(false) || (!autoFreq && shiftHz != 0)) {
        shiftHz = 0;
        reopenModem();
        speech.reset();
        sync = false;
        mistune = 0;
    }

    size_t pos = 0;
    std::vector<RADE_COMP> in(a.nin_max(r_));
    for (size_t need; modem_.size() - pos >= (need = (size_t)a.nin(r_)); pos += need) {
        // The API's scaling for a real signal: int16 * 2 / 16384, which is 4x for +/-1.0 samples.
        // Rotating it shifts the signal; the mirror image this leaves is outside what RADE looks at.
        const double step = -2 * std::numbers::pi * shiftHz / MODEM_RATE;
        for (size_t i = 0; i < need; ++i) {
            const float v = modem_[pos + i] * 4.f;
            in[i] = {v * (float)std::cos(phase_), v * (float)std::sin(phase_)};
            phase_ = std::remainder(phase_ + step, 2 * std::numbers::pi);
        }
        int eoo = 0;
        const bool was = sync;
        int got = a.rx(r_, feat_.data(), &eoo, eoo_.data(), in.data());
        sync = a.sync(r_) != 0;
        if (sync) {
            snrDb = a.snr(r_);
            const float o = a.freq_offset(r_) + shiftHz;
            offsetHz = was ? offsetHz + 0.1f * (o - offsetHz) : o;  // steadies the reading
            if (!was) { a.sd_reset(s_); speech.reset(); }
        }
        mistune = a.mistune(r_);
        const int hint = sync || !autoFreq ? 0 : mistune.load();
        for (int k = 0; k + NB_FEAT <= got; k += NB_FEAT) {
            float pcm[SPEECH_FRAME];
            a.sd_frame(s_, &feat_[k], pcm);
            speech.frame(pcm, SPEECH_FRAME);
            speech_.insert(speech_.end(), pcm, pcm + SPEECH_FRAME);
            ++frames;
        }
        if (hint) { stepShift(hint); pos += need; break; }  // the rest is handled with the next block
    }
    modem_.erase(modem_.begin(), modem_.begin() + pos);

    // Speech arrives in bursts, so hold 200 ms before starting; play out the tail when sync ends.
    owed_ += n * kSpeechRate / inRate_;
    size_t want = (size_t)owed_;
    owed_ -= (double)want;
    if (!playing_ && (speech_.size() >= 3200 || (!sync && !speech_.empty()))) playing_ = true;
    out_.assign(want, 0.f);
    if (playing_) {
        size_t k = std::min(want, speech_.size());
        std::copy_n(speech_.begin(), k, out_.begin());
        speech_.erase(speech_.begin(), speech_.begin() + k);
        if (k < want) playing_ = false;
    }
    return out_;
}
