// Console test tool for Kiwi FreeDV Feeder. GPL-2.0-or-later.
//   kiwi_probe devices | sessions | list [khz]
//   kiwi_probe grid <square> [other square]
//   kiwi_probe meter <device text> <seconds>           shows the loudest level playing on a device
//   kiwi_probe tone <device text> <seconds>            plays a quiet tone and checks what the device received
//   kiwi_probe rade <8 kHz mono wav> [out.wav] [rate] [level dB] [off = no auto frequency]   decodes a RADE V2 recording
//   kiwi_probe rade1 <...>                             the same for RADE V1
//   kiwi_probe run <address> <khz> <usb|lsb> <seconds> [device text] [password] [manual gain]
//   kiwi_probe pan <address> <khz> <seconds>           checks the waterfall stream
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <numbers>
#include <stdexcept>
#include "audio.h"
#include "kiwi_client.h"
#include "kiwi_list.h"
#include "rade_decoder.h"
using Microsoft::WRL::ComPtr;

static OutputDevice find(const std::string& text) {
    for (auto& d : listOutputDevices()) if (narrow(d.name).find(text) != std::string::npos) return d;
    throw std::runtime_error("no device matches " + text);
}

// Lists which programs have audio streams open on which endpoints.
static void sessions() {
    ComPtr<IMMDeviceEnumerator> en;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
    for (EDataFlow fl : {eRender, eCapture}) {
        ComPtr<IMMDeviceCollection> col;
        UINT n = 0;
        en->EnumAudioEndpoints(fl, DEVICE_STATE_ACTIVE, &col);
        col->GetCount(&n);
        for (UINT i = 0; i < n; ++i) {
            ComPtr<IMMDevice> d; ComPtr<IPropertyStore> ps; ComPtr<IAudioSessionManager2> m; ComPtr<IAudioSessionEnumerator> se;
            PROPVARIANT v; PropVariantInit(&v);
            col->Item(i, &d);
            d->OpenPropertyStore(STGM_READ, &ps);
            ps->GetValue(PKEY_Device_FriendlyName, &v);
            int c = 0;
            if (SUCCEEDED(d->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &m)) && SUCCEEDED(m->GetSessionEnumerator(&se)))
                se->GetCount(&c);
            for (int k = 0; k < c; ++k) {
                ComPtr<IAudioSessionControl> sc; ComPtr<IAudioSessionControl2> s2;
                if (FAILED(se->GetSession(k, &sc)) || FAILED(sc.As(&s2))) continue;
                DWORD pid = 0; AudioSessionState st{};
                s2->GetProcessId(&pid);
                s2->GetState(&st);
                wchar_t path[MAX_PATH] = L"?"; DWORD len = MAX_PATH;
                if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) { QueryFullProcessImageNameW(h, 0, path, &len); CloseHandle(h); }
                const wchar_t* b = wcsrchr(path, L'\\');
                if (pid) printf("%-7s %-8s %-28s %s\n", fl == eRender ? "PLAY" : "RECORD", st == AudioSessionStateActive ? "active" : "idle",
                                narrow(b ? b + 1 : path).c_str(), narrow(v.pwszVal).c_str());
            }
            PropVariantClear(&v);
        }
    }
}

static int tone(const std::string& dev, int secs) {
    OutputDevice d = find(dev);
    printf("device: %s\n", narrow(d.name).c_str());
    auto p = std::make_shared<Pipeline>(48000, 400, 0);
    ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> md; ComPtr<IAudioClient> ac; ComPtr<IAudioCaptureClient> cc;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
    en->GetDevice(d.id.c_str(), &md);
    md->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac);
    WAVEFORMATEX f{WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 48000 * 8, 8, 32, 0};
    HRESULT hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 10000000, 0, &f, nullptr);
    if (FAILED(hr) || FAILED(ac->GetService(IID_PPV_ARGS(&cc)))) { printf("loopback open failed 0x%08lX\n", (unsigned long)hr); return 1; }
    ac->Start();
    std::vector<float> got, blk(512);
    {
        AudioOutput out(p, d.id, [](std::string e) { printf("audio failed: %s\n", e.c_str()); });
        ULONGLONG t0 = GetTickCount64();
        const double rate = 12000.049;
        for (long long n = 0; GetTickCount64() - t0 < (ULONGLONG)secs * 1000;) {
            while (n < (GetTickCount64() - t0) / 1000.0 * rate) {
                for (auto& s : blk) s = float(0.03 * std::sin(2 * std::numbers::pi * 1500 * double(n++) / rate));
                p->feed(blk.data(), blk.size(), rate);
            }
            UINT32 k = 0;
            while (SUCCEEDED(cc->GetNextPacketSize(&k)) && k) {
                BYTE* b; UINT32 fr; DWORD fl;
                cc->GetBuffer(&b, &fr, &fl, nullptr, nullptr);
                for (UINT32 i = 0; i < fr; ++i) got.push_back((fl & AUDCLNT_BUFFERFLAGS_SILENT) ? 0.f : reinterpret_cast<float*>(b)[2 * i]);
                cc->ReleaseBuffer(fr);
            }
            Sleep(5);
        }
    }
    if (got.size() < 96000) { printf("only %zu samples came back\n", got.size()); return 1; }
    // Fit a windowed sinusoid to the last second and compare the remainder.
    size_t N = 48000, o = got.size() - N - 4800;
    double best = 0, bf = 0;
    std::complex<double> ba;
    for (double fr = 1498; fr <= 1502; fr += 0.02) {
        std::complex<double> a = 0;
        for (size_t i = 0; i < N; ++i) a += double(got[o + i]) * std::polar(1.0, -2 * std::numbers::pi * fr * double(i) / 48000);
        if (std::abs(a) > best) { best = std::abs(a); bf = fr; ba = a * (2.0 / N); }
    }
    double err = 0, sig = 0;
    for (size_t i = 0; i < N; ++i) {
        double m = (ba * std::polar(1.0, 2 * std::numbers::pi * bf * double(i) / 48000)).real();
        sig += m * m;
        err += (got[o + i] - m) * (got[o + i] - m);
    }
    double snr = 10 * std::log10(sig / (err + 1e-20));
    printf("device received: %.2f Hz, level %.4f (sent 0.0300), SNR %.1f dB, gaps %u\n", bf, std::abs(ba), snr, p->gaps.load());
    return snr > 30 && p->gaps == 0 ? 0 : 1;
}

static int run(int c, char** v) {
    KiwiClient::Config cfg{parseKiwiAddress(v[2])};
    if (c > 7) cfg.password = v[7];
    int secs = atoi(v[5]);
    auto p = std::make_shared<Pipeline>(48000, 400, 0);
    std::unique_ptr<AudioOutput> out;
    if (c > 6 && *v[6]) out = std::make_unique<AudioOutput>(p, find(v[6]).id, [](std::string e) { printf("audio failed: %s\n", e.c_str()); });
    auto k = std::make_shared<KiwiClient>(cfg);
    auto samples = std::make_shared<std::atomic<long long>>(0);
    auto closed = std::make_shared<std::atomic<bool>>(false);
    k->trace = [](const std::string& s) { if (s != "> SET keepalive") printf("  %s\n", s.c_str()); };
    k->onStatus = [](std::string s) { printf("status: %s\n", s.c_str()); };
    k->onAudio = [=](const float* x, size_t n, double r) { *samples += n; p->feed(x, n, r); };
    k->onClosed = [=](KiwiEnd e, std::string s) { printf("closed: [%s] %s\n", e == KiwiEnd::Network ? "network" : e == KiwiEnd::Limit ? "limit" : e == KiwiEnd::Silent ? "silent" : "refused", s.c_str()); *closed = true; };
    k->tune(atof(v[3]), v[4], 50, 3000);
    if (c > 8) k->setAgc(false, atoi(v[8]));
    k->start();
    std::vector<float> sink(480);
    ULONGLONG t0 = GetTickCount64(), pulled = 0, rep = 5000;
    while (GetTickCount64() - t0 < (ULONGLONG)secs * 1000 && !*closed) {
        Sleep(10);
        ULONGLONG t = GetTickCount64() - t0;
        if (!out) for (; pulled < t / 10; ++pulled) p->pull(sink.data(), 480);
        if (t > rep) {
            rep += 5000;
            printf("%3llus rate %.3f, audio %.1fs, rssi %.0f dBm, peak %.0f dBFS, buffer %.0f ms, trim %+.0f ppm, gaps %u, overflows %u, trims %u, lost frames %u\n",
                   t / 1000, k->sampleRate.load(), k->sampleRate > 0 ? *samples / k->sampleRate : 0.0, k->rssi.load(), p->peakDb.load(),
                   p->bufferMs(), p->driftPpm.load(), p->gaps.load(), p->overflows.load(), p->trims.load(), k->seqGaps.load());
        }
    }
    k->stop();
    Sleep(500);
    return *closed ? 2 : 0;
}

// Decodes an 8 kHz mono WAV, optionally shifted to 12 kHz first as a Kiwi would deliver it.
static int radeFile(const char* inName, const char* outName, double rate, double levelDb, bool autoFreq, int version) {
    FILE* f = nullptr;
    if (fopen_s(&f, inName, "rb")) throw std::runtime_error("can't open the WAV");
    fseek(f, 44, SEEK_SET);
    std::vector<short> s(1 << 24);
    s.resize(fread(s.data(), 2, s.size(), f));
    fclose(f);
    std::vector<float> x(s.size()), y, all;
    for (size_t i = 0; i < s.size(); ++i) x[i] = std::round(s[i] * (float)std::pow(10, levelDb / 20)) / 32768.f;
    if (rate != 8000) { StreamResampler r; r.process(x.data(), x.size(), rate / 8000, y); x.swap(y); }
    RadeDecoder d(version);
    d.autoFreq = autoFreq;
    int hint = 0;
    LARGE_INTEGER q, a, b;
    QueryPerformanceFrequency(&q);
    double worst = 0, total = 0, snr = 0;
    size_t blocks = 0, synced = 0;
    double firstSync = -1;
    for (size_t i = 0; i + 512 <= x.size(); i += 512, ++blocks) {
        QueryPerformanceCounter(&a);
        auto& o = d.process(&x[i], 512, rate);
        QueryPerformanceCounter(&b);
        double ms = 1000.0 * double(b.QuadPart - a.QuadPart) / double(q.QuadPart);
        worst = std::max(worst, ms);
        total += ms;
        if (d.mistune) hint = d.mistune;
        if (d.sync && firstSync < 0) firstSync = i / rate;
        if (d.sync) { ++synced; snr += d.snrDb; }
        all.insert(all.end(), o.begin(), o.end());
    }
    double e = 0;
    for (float v : all) e += v * v;
    double dur = x.size() / rate;
    printf("%.0f Hz in: %.1f s, in sync %.0f%%, mean SNR %.1f dB, %.1f s speech decoded, rms %.3f, CPU %.1f%%, worst block %.1f ms (block lasts %.1f ms), first lock %.1f s, offset %+.0f Hz, last hint %+d\n",
           rate, dur, 100.0 * synced / blocks, synced ? snr / synced : 0.0, d.frames * 0.01, std::sqrt(e / all.size()), total / dur / 10, worst, 512000 / rate, firstSync, d.offsetHz.load(), hint);
    printf("speech level: average %.1f dBFS, peak %.1f dBFS, talking %.1f s\n", d.speech.averageDb.load(), d.speech.peakDb.load(), d.speech.talking * 0.01);
    if (outName && !fopen_s(&f, outName, "wb")) {
        unsigned n = (unsigned)all.size() * 2, h[11] = {0x46464952, 36 + n, 0x45564157, 0x20746d66, 16, 0x10001, 16000, 32000, 0x100002, 0x61746164, n};
        fwrite(h, 4, 11, f);
        for (float v : all) { short q16 = (short)(std::clamp(v, -1.f, 1.f) * 32767); fwrite(&q16, 2, 1, f); }
        fclose(f);
    }
    return d.frames ? 0 : 1;
}

static int pan(char** v) {
    KiwiClient::Config cfg{parseKiwiAddress(v[2])};
    cfg.waterfall = true;
    auto k = std::make_shared<KiwiClient>(cfg);
    auto rows = std::make_shared<std::atomic<int>>(0);
    auto closed = std::make_shared<std::atomic<bool>>(false);
    const double khz = atof(v[3]);
    k->trace = [](const std::string& s) { if (s != "> SET keepalive" && s.find("load_") == s.npos) printf("  %s\n", s.c_str()); };
    k->onStatus = [](std::string) {};
    k->onReady = [] { puts("ready"); };
    k->onWaterfall = [=](WaterfallRow r) {
        if ((*rows)++ % 40 == 0) {
            auto m = std::max_element(r.db.begin(), r.db.end());
            printf("%.3f to %.3f kHz, %zu bins, strongest %.0f dBm at %.3f kHz\n", r.startKhz, r.startKhz + r.spanKhz, r.db.size(), *m,
                   r.startKhz + r.spanKhz * double(m - r.db.begin()) / double(r.db.size()));
        }
    };
    k->onClosed = [=](KiwiEnd, std::string s) { printf("closed: %s\n", s.c_str()); *closed = true; };
    k->setView(11, khz);
    k->start();
    for (int i = 0; i < atoi(v[4]) * 10 && !*closed; ++i) Sleep(100);
    k->stop();
    Sleep(300);
    printf("%d rows\n", rows->load());
    return *rows ? 0 : 1;
}

int main(int c, char** v) {
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
    std::string cmd = c > 1 ? v[1] : "";
    try {
        if (cmd == "devices") { for (auto& d : listOutputDevices()) puts(narrow(d.name).c_str()); return 0; }
        if (cmd == "sessions") { sessions(); return 0; }
        if (cmd == "list") {
            auto l = fetchKiwiList();
            double hz = c > 2 ? atof(v[2]) * 1000 : 0;
            printf("%zu receivers\n", l.size());
            for (auto& r : l) if (!hz || (r.loHz <= hz && hz <= r.hiHz && r.users < r.usersMax))
                printf("%d/%d apps %d snr %d %s | %s\n", r.users, r.usersMax, r.appSlots, r.snr, narrow(r.url).c_str(), narrow(r.loc).c_str());
            return 0;
        }
        if (cmd == "grid" && c > 2) {
            auto a = gridToLatLon(v[2]), b = c > 3 ? gridToLatLon(v[3]) : a;
            if (!a || !b) { puts("not a grid square"); return 1; }
            printf("%.4f, %.4f  distance %.0f km\n", a->first, a->second, distanceKm(*a, *b));
            return 0;
        }
        if (cmd == "meter" && c > 3) {  // loudest level a device plays, from any program
            ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> d; ComPtr<IAudioMeterInformation> m;
            CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
            if (FAILED(en->GetDevice(find(v[2]).id.c_str(), &d)) || FAILED(d->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr, &m))) return 1;
            float top = 0, p = 0;
            for (int i = 0; i < atof(v[3]) * 100; ++i, Sleep(10)) if (SUCCEEDED(m->GetPeakValue(&p))) top = std::max(top, p);
            printf("peak %.4f\n", top);
            return 0;
        }
        if (cmd == "tone" && c > 3) return tone(v[2], atoi(v[3]));
        if ((cmd == "rade" || cmd == "rade1") && c > 2) return radeFile(v[2], c > 3 ? v[3] : nullptr, c > 4 ? atof(v[4]) : 11999.0, c > 5 ? atof(v[5]) : 0.0, c <= 6 || strcmp(v[6], "off"), cmd == "rade1" ? 1 : 2);
        if (cmd == "pan" && c > 4) return pan(v);
        if (cmd == "run" && c > 5) return run(c, v);
    } catch (const std::exception& e) { printf("error: %s\n", e.what()); return 1; }
    puts("usage: kiwi_probe devices | sessions | list [khz] | tone <device> <secs> | run <address> <khz> <usb|lsb> <secs> [device] [password]");
    return 1;
}
