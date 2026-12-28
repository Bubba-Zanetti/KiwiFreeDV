// Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#include "audio.h"
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <avrt.h>
#include <wrl/client.h>
#include <algorithm>
#include <stdexcept>
using Microsoft::WRL::ComPtr;

namespace {
struct Com {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Com() { if (SUCCEEDED(hr)) CoUninitialize(); }
};
void check(HRESULT hr, const char* what) {
    if (SUCCEEDED(hr)) return;
    char b[160];
    const char* why = hr == AUDCLNT_E_DEVICE_IN_USE ? " (another program has exclusive use of it)"
                    : hr == AUDCLNT_E_DEVICE_INVALIDATED ? " (the device was removed or restarted)" : "";
    snprintf(b, sizeof b, "%s failed, error 0x%08lX%s", what, (unsigned long)hr, why);
    throw std::runtime_error(b);
}
int rank(const std::wstring& n) {
    std::wstring l = n;
    for (auto& c : l) c = (wchar_t)towlower(c);
    if (l.find(L"voicemeeter") == l.npos) return 3;
    if (l.find(L"aux input") != l.npos) return 0;
    return l.find(L"input") != l.npos ? 1 : 2;
}
}  // namespace

std::wstring defaultOutputId() {
    Com com;
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> d;
    LPWSTR id = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
        FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &d)) || FAILED(d->GetId(&id))) return L"";
    std::wstring s = id;
    CoTaskMemFree(id);
    return s;
}

std::vector<OutputDevice> listOutputDevices() {
    Com com;
    std::vector<OutputDevice> out;
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDeviceCollection> col;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)), "Listing sound devices");
    check(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col), "Listing sound devices");
    UINT n = 0;
    col->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        ComPtr<IMMDevice> d;
        ComPtr<IPropertyStore> ps;
        LPWSTR id = nullptr;
        if (FAILED(col->Item(i, &d)) || FAILED(d->GetId(&id))) continue;
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) &&
            SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
            out.push_back({id, v.pwszVal});
        PropVariantClear(&v);
        CoTaskMemFree(id);
    }
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) {
        int ra = rank(a.name), rb = rank(b.name);
        return ra != rb ? ra < rb : a.name < b.name;
    });
    return out;
}

AudioOutput::AudioOutput(std::shared_ptr<Pipeline> p, const std::wstring& id, std::function<void(std::string)> onFail)
    : pipe_(std::move(p)), onFail_(std::move(onFail)),
      ready_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
    th_ = std::thread(&AudioOutput::run, this, id);
    WaitForSingleObject(ready_, INFINITE);
    if (!openError_.empty()) {
        th_.join();
        CloseHandle(ready_);
        CloseHandle(stop_);
        throw std::runtime_error(openError_);
    }
}

AudioOutput::~AudioOutput() {
    SetEvent(stop_);
    th_.join();
    CloseHandle(ready_);
    CloseHandle(stop_);
}

void AudioOutput::run(std::wstring id) {
    Com com;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr), task = nullptr;
    bool opened = false;
    try {
        ComPtr<IMMDeviceEnumerator> en;
        ComPtr<IMMDevice> dev;
        ComPtr<IAudioClient> ac;
        ComPtr<IAudioRenderClient> rc;
        check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)), "Opening the sound system");
        check(en->GetDevice(id.c_str(), &dev), "Finding the device");
        check(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac), "Opening the device");
        WAVEFORMATEX f{WAVE_FORMAT_IEEE_FLOAT, 2, kRate, kRate * 8, 8, 32, 0};
        check(ac->Initialize(AUDCLNT_SHAREMODE_SHARED,
                             AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                 AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                             1000000 /* 100 ms */, 0, &f, nullptr), "Starting the device");
        UINT32 size = 0;
        check(ac->GetBufferSize(&size), "Reading the buffer size");
        check(ac->SetEventHandle(ev), "Setting up the device");
        check(ac->GetService(IID_PPV_ARGS(&rc)), "Setting up the device");
        std::vector<float> mono(size);
        auto fill = [&] {
            UINT32 pad = 0;
            check(ac->GetCurrentPadding(&pad), "Playing audio");
            UINT32 n = size - pad;
            if (!n) return;
            BYTE* b;
            check(rc->GetBuffer(n, &b), "Playing audio");
            pipe_->pull(mono.data(), n);
            float* o = reinterpret_cast<float*>(b);
            for (UINT32 i = 0; i < n; ++i) o[2 * i] = o[2 * i + 1] = mono[i];
            check(rc->ReleaseBuffer(n, 0), "Playing audio");
        };
        fill();
        check(ac->Start(), "Starting playback");
        DWORD idx = 0;
        task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &idx);
        opened = true;
        SetEvent(ready_);
        HANDLE hs[2] = {stop_, ev};
        for (;;) {
            DWORD w = WaitForMultipleObjects(2, hs, FALSE, 2000);
            if (w == WAIT_OBJECT_0) break;
            if (w == WAIT_TIMEOUT) throw std::runtime_error("The sound device stopped taking audio");
            fill();
        }
        ac->Stop();
    } catch (const std::exception& e) {
        if (opened) onFail_(e.what());
        else { openError_ = e.what(); SetEvent(ready_); }
    }
    if (task) AvRevertMmThreadCharacteristics(task);
    CloseHandle(ev);
}
