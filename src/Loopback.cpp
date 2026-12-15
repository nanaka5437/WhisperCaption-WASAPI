#include "Loopback.h"
#include "Recognizer.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <utility>

namespace {
using Microsoft::WRL::ComPtr;
constexpr DWORD SampleRate = 48000;
constexpr WORD Channels = 2;
constexpr DWORD WaitMs = 100;
constexpr UINT32 SilenceFrames = SampleRate * WaitMs / 1000;
constexpr std::array<short, SilenceFrames * Channels> Silence{};

HRESULT CreateEnumerator(ComPtr<IMMDeviceEnumerator>& enumerator)
{
    return CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
        CLSCTX_INPROC_SERVER, IID_PPV_ARGS(enumerator.ReleaseAndGetAddressOf()));
}

HRESULT Drain(IAudioCaptureClient& capture, Recognizer& recognizer, HANDLE stop)
{
    UINT32 frames = 0;
    HRESULT hr;
    while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
        hr = capture.GetNextPacketSize(&frames);
        if (FAILED(hr) || !frames)
            return hr;
        BYTE* data = nullptr;
        DWORD flags = 0;
        hr = capture.GetBuffer(&data, &frames, &flags, nullptr, nullptr);
        if (hr == AUDCLNT_S_BUFFER_EMPTY || FAILED(hr))
            return hr;
        if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
            UINT32 remaining = frames;
            while (remaining) {
                const UINT32 count = (std::min)(remaining, SilenceFrames);
                recognizer.Push(Silence.data(), count, Channels);
                remaining -= count;
            }
        } else {
            recognizer.Push(reinterpret_cast<const short*>(data), frames, Channels);
        }
        hr = capture.ReleaseBuffer(frames);
        if (FAILED(hr))
            return hr;
    }
    return S_OK;
}

HRESULT Capture(const std::wstring& id, Recognizer& recognizer, HANDLE stop,
    std::atomic<HRESULT>& status)
{
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CreateEnumerator(enumerator);
    if (FAILED(hr))
        return hr;
    ComPtr<IMMDevice> device;
    hr = id.empty() ? enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device)
                    : enumerator->GetDevice(id.c_str(), &device);
    if (FAILED(hr))
        return hr;
    ComPtr<IAudioClient> client;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER,
        nullptr, reinterpret_cast<void**>(client.GetAddressOf()));
    if (FAILED(hr))
        return hr;

    // The shared-mode audio engine converts the endpoint mix to the
    // 48 kHz signed PCM expected by the existing recognizer.
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = Channels;
    format.nSamplesPerSec = SampleRate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = Channels * sizeof(short);
    format.nAvgBytesPerSec = SampleRate * format.nBlockAlign;
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
        0, 0, &format, nullptr);
    if (FAILED(hr))
        return hr;
    const HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ready)
        return HRESULT_FROM_WIN32(GetLastError());

    ComPtr<IAudioCaptureClient> capture;
    hr = client->SetEventHandle(ready);
    if (SUCCEEDED(hr))
        hr = client->GetService(IID_PPV_ARGS(capture.GetAddressOf()));
    if (SUCCEEDED(hr))
        hr = client->Start();
    if (SUCCEEDED(hr)) {
        status = S_OK;
        const HANDLE events[] = {stop, ready};
        while (SUCCEEDED(hr)) {
            const DWORD wait = WaitForMultipleObjects(2, events, FALSE, WaitMs);
            if (wait == WAIT_OBJECT_0)
                break;
            if (wait == WAIT_OBJECT_0 + 1) {
                hr = Drain(*capture.Get(), recognizer, stop);
            } else if (wait == WAIT_TIMEOUT) {
                // Loopback can stop delivering packets when playback goes idle.
                // Give Whisper the silence it needs to finalize a trailing line.
                UINT32 frames = 0;
                hr = capture->GetNextPacketSize(&frames);
                if (SUCCEEDED(hr) && frames)
                    hr = Drain(*capture.Get(), recognizer, stop);
                else if (SUCCEEDED(hr))
                    recognizer.Push(Silence.data(), SilenceFrames, Channels);
            } else {
                hr = HRESULT_FROM_WIN32(GetLastError());
            }
        }
        client->Stop();
    }
    capture.Reset();
    client.Reset();
    CloseHandle(ready);
    return hr;
}
}

HRESULT ListOutputs(std::vector<OutputDevice>& outputs)
{
    outputs.clear();
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CreateEnumerator(enumerator);
    if (FAILED(hr))
        return hr;
    ComPtr<IMMDeviceCollection> collection;
    hr = enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection);
    if (FAILED(hr))
        return hr;
    UINT count = 0;
    hr = collection->GetCount(&count);
    if (FAILED(hr))
        return hr;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(collection->Item(i, &device)))
            continue;
        LPWSTR id = nullptr;
        if (FAILED(device->GetId(&id)))
            continue;
        OutputDevice output{id, id};
        CoTaskMemFree(id);
        ComPtr<IPropertyStore> properties;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties))) {
            PROPVARIANT friendly{};
            if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &friendly))
                    && friendly.vt == VT_LPWSTR && friendly.pwszVal)
                output.Name = friendly.pwszVal;
            PropVariantClear(&friendly);
        }
        outputs.push_back(std::move(output));
    }
    return S_OK;
}

Loopback::~Loopback()
{
    Stop();
}

HRESULT Loopback::Start(std::wstring deviceId, Recognizer& recognizer)
{
    Stop();
    m_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_stop)
        return HRESULT_FROM_WIN32(GetLastError());
    m_status = S_FALSE;
    try {
        m_thread = std::thread([this, id = std::move(deviceId), &recognizer] {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            if (SUCCEEDED(hr)) {
                hr = Capture(id, recognizer, m_stop, m_status);
                CoUninitialize();
            }
            m_status = hr;
        });
    } catch (...) {
        Stop();
        return E_FAIL;
    }
    return S_OK;
}

void Loopback::Stop()
{
    if (!m_stop)
        return;
    SetEvent(m_stop);
    if (m_thread.joinable())
        m_thread.join();
    CloseHandle(m_stop);
    m_stop = nullptr;
}
