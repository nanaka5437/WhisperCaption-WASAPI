#include "Loopback.h"
#include "Recognizer.h"
#include "Resampler.h"

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <ksmedia.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <memory>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
struct CloseHandleOnExit {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;
struct CoTaskMemFreeOnExit {
    void operator()(void* memory) const { CoTaskMemFree(memory); }
};
using WaveFormatPtr = std::unique_ptr<WAVEFORMATEX, CoTaskMemFreeOnExit>;

constexpr DWORD SampleRate = 48000;
constexpr WORD Channels = 2;
constexpr DWORD WaitMs = 100;
constexpr REFERENCE_TIME BufferDuration = 200 * 10000; // 200 ms in 100 ns units
constexpr UINT32 SilenceFrames = SampleRate * WaitMs / 1000;
constexpr std::array<short, SilenceFrames * Channels> Silence{};

// The most silence added at once: more than this passed while the PC was asleep.
constexpr long long MaxSilenceUs = 2000000;

bool IsRecoverableError(HRESULT hr)
{
    return hr == AUDCLNT_E_DEVICE_INVALIDATED
        || hr == AUDCLNT_E_RESOURCES_INVALIDATED // The stream was suspended
        || hr == AUDCLNT_E_DEVICE_IN_USE         // Another app has the device in exclusive mode
        || hr == AUDCLNT_E_SERVICE_NOT_RUNNING
        || hr == AUDCLNT_E_ENDPOINT_CREATE_FAILED
        || hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

short FloatToPcm16(float sample)
{
    if (!std::isfinite(sample))
        return 0;
    const float clamped = std::clamp(sample, -1.0f, 1.0f);
    const long scaled = std::lround(clamped * 32767.0f);
    return static_cast<short>(std::clamp<long>(scaled, -32768, 32767));
}

// Pushes 48 kHz frames of silence.
void PushSilentFrames(UINT32 frames, Recognizer& recognizer)
{
    while (frames) {
        const UINT32 count = (std::min)(frames, SilenceFrames);
        recognizer.Push(Silence.data(), count, Channels);
        frames -= count;
    }
}

class PcmConverter {
public:
    bool Configure(const WAVEFORMATEX& format)
    {
        Reset();
        if (format.nSamplesPerSec == 0 || format.nChannels == 0 || format.nChannels > 32)
            return false;
        const WORD bytesPerSample = format.wBitsPerSample / 8;
        if (bytesPerSample == 0 || format.wBitsPerSample % 8 != 0)
            return false;
        if (format.nBlockAlign < static_cast<WORD>(format.nChannels * bytesPerSample))
            return false;

        bool isFloat = false;
        bool isPcm = false;
        if (format.wFormatTag == WAVE_FORMAT_PCM) {
            isPcm = true;
        } else if (format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
            isFloat = true;
        } else if (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE && format.cbSize >= 22) {
            const auto& ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(format);
            if (IsEqualGUID(ext.SubFormat, KSDATAFORMAT_SUBTYPE_PCM))
                isPcm = true;
            else if (IsEqualGUID(ext.SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT))
                isFloat = true;
        }

        if (isPcm) {
            switch (format.wBitsPerSample) {
            case 8: m_kind = SampleKind::Pcm8; break;
            case 16:
                m_kind = (format.nSamplesPerSec == SampleRate && format.nChannels == Channels
                    && format.nBlockAlign == Channels * sizeof(short))
                    ? SampleKind::DirectPcm16 : SampleKind::Pcm16;
                break;
            case 24: m_kind = SampleKind::Pcm24; break;
            case 32: m_kind = SampleKind::Pcm32; break;
            default: return false;
            }
        } else if (isFloat && format.wBitsPerSample == 32) {
            m_kind = SampleKind::Float32;
        } else {
            return false;
        }

        m_srcRate = format.nSamplesPerSec;
        m_channels = format.nChannels;
        m_blockAlign = format.nBlockAlign;
        return true;
    }

    void Reset()
    {
        m_resampler = {};
    }

    void PushSilence(UINT32 frames, Recognizer& recognizer)
    {
        if (frames == 0)
            return;
        if (m_srcRate != SampleRate) {
            m_mono.assign(frames, 0.0f);
            Resample(recognizer);
            return;
        }
        PushSilentFrames(frames, recognizer);
    }

    void Push(const BYTE* data, UINT32 frames, Recognizer& recognizer)
    {
        if (!data || frames == 0)
            return;
        if (m_kind == SampleKind::DirectPcm16) {
            recognizer.Push(reinterpret_cast<const short*>(data), frames, Channels);
            return;
        }

        m_mono.resize(frames);
        const float invChannels = 1.0f / static_cast<float>(m_channels);
        for (UINT32 i = 0; i < frames; ++i) {
            const BYTE* frame = data + static_cast<size_t>(i) * m_blockAlign;
            float sum = 0.0f;
            for (WORD ch = 0; ch < m_channels; ++ch) {
                sum += ReadSample(frame, ch);
            }
            m_mono[i] = sum * invChannels;
        }

        if (m_srcRate == SampleRate) {
            m_out.resize(frames);
            for (UINT32 i = 0; i < frames; ++i)
                m_out[i] = FloatToPcm16(m_mono[i]);
            recognizer.Push(m_out.data(), m_out.size(), 1);
            return;
        }

        Resample(recognizer);
    }

private:
    void Resample(Recognizer& recognizer)
    {
        m_out.clear();
        m_resampler.Push(m_mono, m_srcRate, [&](float sample) {
            m_out.push_back(FloatToPcm16(sample));
        });
        if (!m_out.empty())
            recognizer.Push(m_out.data(), m_out.size(), 1);
    }

    enum class SampleKind { DirectPcm16, Pcm8, Pcm16, Pcm24, Pcm32, Float32 };

    float ReadSample(const BYTE* frame, WORD ch) const
    {
        switch (m_kind) {
        case SampleKind::Pcm8:
            return (static_cast<int>(frame[ch]) - 128) / 128.0f;
        case SampleKind::Pcm16:
        case SampleKind::DirectPcm16: {
            int16_t v = 0;
            std::memcpy(&v, frame + static_cast<size_t>(ch) * 2, sizeof(v));
            return v / 32768.0f;
        }
        case SampleKind::Pcm24: {
            const BYTE* p = frame + static_cast<size_t>(ch) * 3;
            int32_t v = static_cast<int32_t>(p[0])
                | (static_cast<int32_t>(p[1]) << 8)
                | (static_cast<int32_t>(static_cast<int8_t>(p[2])) << 16);
            return v / 8388608.0f;
        }
        case SampleKind::Pcm32: {
            int32_t v = 0;
            std::memcpy(&v, frame + static_cast<size_t>(ch) * 4, sizeof(v));
            return static_cast<float>(v / 2147483648.0);
        }
        case SampleKind::Float32: {
            float v = 0.0f;
            std::memcpy(&v, frame + static_cast<size_t>(ch) * 4, sizeof(v));
            return std::isfinite(v) ? v : 0.0f;
        }
        }
        return 0.0f;
    }

    SampleKind m_kind = SampleKind::DirectPcm16;
    DWORD m_srcRate = SampleRate;
    WORD m_channels = Channels;
    WORD m_blockAlign = Channels * sizeof(short);
    Resampler48k m_resampler;
    std::vector<float> m_mono;
    std::vector<short> m_out;
};

HRESULT CreateEnumerator(ComPtr<IMMDeviceEnumerator>& enumerator)
{
    return CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
        CLSCTX_INPROC_SERVER, IID_PPV_ARGS(enumerator.ReleaseAndGetAddressOf()));
}

class DefaultOutputWatcher final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    IMMNotificationClient, Microsoft::WRL::FtmBase> {
public:
    HRESULT Initialize()
    {
        m_changed.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        return m_changed ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }

    HANDLE Event() const { return m_changed.get(); }

    STDMETHODIMP OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    STDMETHODIMP OnDeviceAdded(LPCWSTR) override { return S_OK; }
    STDMETHODIMP OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    STDMETHODIMP OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

    STDMETHODIMP OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
    {
        if (flow == eRender && role == eMultimedia && m_changed)
            SetEvent(m_changed.get());
        return S_OK;
    }

private:
    Handle m_changed;
};

HRESULT Drain(IAudioCaptureClient& capture, PcmConverter& converter,
    Recognizer& recognizer, HANDLE stop, bool& receivedPacket)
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
        if (frames > 0) {
            if (receivedPacket && (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)) {
                converter.Reset();
                recognizer.NotifyDiscontinuity();
            }
            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data)
                converter.PushSilence(frames, recognizer);
            else
                converter.Push(data, frames, recognizer);
            receivedPacket = true;
        }
        hr = capture.ReleaseBuffer(frames);
        if (FAILED(hr))
            return hr;
    }
    return S_OK;
}

HRESULT OpenOutput(IMMDeviceEnumerator& enumerator, const std::wstring& id, ComPtr<IAudioClient>& client)
{
    ComPtr<IMMDevice> device;
    HRESULT hr = id.empty() ? enumerator.GetDefaultAudioEndpoint(eRender, eMultimedia, &device)
                            : enumerator.GetDevice(id.c_str(), &device);
    if (FAILED(hr))
        return hr;
    return device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER,
        nullptr, reinterpret_cast<void**>(client.ReleaseAndGetAddressOf()));
}

class Activation final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    IActivateAudioInterfaceCompletionHandler, Microsoft::WRL::FtmBase> {
public:
    ~Activation() override
    {
        if (m_mtaCookie)
            CoDecrementMTAUsage(m_mtaCookie);
    }

    HRESULT Open(DWORD pid, HANDLE stop, HANDLE process, ComPtr<IAudioClient>& client)
    {
        m_ready.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!m_ready)
            return HRESULT_FROM_WIN32(GetLastError());
        // Keep the process MTA alive until this handler is released, even if Open() returns early.
        HRESULT hr = CoIncrementMTAUsage(&m_mtaCookie);
        if (FAILED(hr))
            return hr;
        m_params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        m_params.ProcessLoopbackParams.TargetProcessId = pid;
        m_params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
        m_variant.vt = VT_BLOB;
        m_variant.blob.cbSize = sizeof(m_params);
        m_variant.blob.pBlobData = reinterpret_cast<BYTE*>(&m_params);
        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
            __uuidof(IAudioClient), &m_variant, this, operation.GetAddressOf());
        if (FAILED(hr))
            return hr;
        const HANDLE events[] = {stop, process, m_ready.get()};
        const DWORD wait = WaitForMultipleObjects(3, events, FALSE, 5000);
        if (wait == WAIT_OBJECT_0)
            return S_FALSE;
        if (wait == WAIT_OBJECT_0 + 1)
            return HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
        if (wait == WAIT_TIMEOUT)
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if (wait != WAIT_OBJECT_0 + 2)
            return HRESULT_FROM_WIN32(GetLastError());
        HRESULT activationResult = E_FAIL;
        ComPtr<IUnknown> activated;
        hr = operation->GetActivateResult(&activationResult, activated.GetAddressOf());
        if (FAILED(hr))
            return hr;
        if (FAILED(activationResult))
            return activationResult;
        return activated ? activated.As(&client) : E_NOINTERFACE;
    }

    STDMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override
    {
        SetEvent(m_ready.get());
        return S_OK;
    }

private:
    CO_MTA_USAGE_COOKIE m_mtaCookie = nullptr;
    Handle m_ready;
    AUDIOCLIENT_ACTIVATION_PARAMS m_params{};
    PROPVARIANT m_variant{};
};

HRESULT InitializeClient(IAudioClient& client, bool isProcessLoopback, PcmConverter& converter)
{
    // Prefer the shared-mode audio engine converting the endpoint mix to the
    // 48 kHz signed PCM expected by the recognizer.
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = Channels;
    format.nSamplesPerSec = SampleRate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = Channels * sizeof(short);
    format.nAvgBytesPerSec = SampleRate * format.nBlockAlign;
    DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    if (!isProcessLoopback)
        flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    HRESULT hr = client.Initialize(AUDCLNT_SHAREMODE_SHARED, flags, BufferDuration, 0, &format, nullptr);
    if (SUCCEEDED(hr)) {
        return converter.Configure(format) ? S_OK : AUDCLNT_E_UNSUPPORTED_FORMAT;
    }
    if (isProcessLoopback || (hr != AUDCLNT_E_UNSUPPORTED_FORMAT && hr != E_INVALIDARG))
        return hr;

    // Fallback for endpoints that reject AUTOCONVERTPCM: open in the endpoint's mix format
    // and convert to 48 kHz mono PCM in software.
    WAVEFORMATEX* rawMix = nullptr;
    HRESULT mixHr = client.GetMixFormat(&rawMix);
    if (FAILED(mixHr) || !rawMix)
        return hr;
    WaveFormatPtr mixFormat(rawMix);
    if (!converter.Configure(*mixFormat))
        return hr;
    return client.Initialize(AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        BufferDuration, 0, mixFormat.get(), nullptr);
}

HRESULT Capture(const std::wstring& id, AudioProcess target, Recognizer& recognizer,
    HANDLE stop, std::atomic<HRESULT>& status)
{
    Handle process;
    if (target.Id) {
        process.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, target.Id));
        if (!process)
            return HRESULT_FROM_WIN32(GetLastError());
        if (WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
            return HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!GetProcessTimes(process.get(), &created, &exited, &kernel, &user))
            return HRESULT_FROM_WIN32(GetLastError());
        if (CompareFileTime(&created, &target.Created) != 0)
            return HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
    }

    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<DefaultOutputWatcher> watcher;
    bool watcherRegistered = false;
    if (!target.Id) {
        HRESULT hr = CreateEnumerator(enumerator);
        if (FAILED(hr))
            return hr;
        if (id.empty()) {
            watcher = Microsoft::WRL::Make<DefaultOutputWatcher>();
            if (!watcher)
                return E_OUTOFMEMORY;
            hr = watcher->Initialize();
            if (FAILED(hr))
                return hr;
            hr = enumerator->RegisterEndpointNotificationCallback(watcher.Get());
            if (SUCCEEDED(hr))
                watcherRegistered = true;
            else
                watcher.Reset();
        }
    }

    struct UnregisterWatcher {
        IMMDeviceEnumerator* enumerator = nullptr;
        IMMNotificationClient* client = nullptr;
        ~UnregisterWatcher()
        {
            if (enumerator && client)
                enumerator->UnregisterEndpointNotificationCallback(client);
        }
    } unregisterWatcher{watcherRegistered ? enumerator.Get() : nullptr,
                        watcherRegistered ? watcher.Get() : nullptr};

    bool connectedOnce = false;
    int consecutiveFailures = 0;

    while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
        if (process && WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
            return HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
        if (watcher)
            ResetEvent(watcher->Event());

        ComPtr<IAudioClient> client;
        HRESULT hr = E_FAIL;
        if (target.Id) {
            const auto activation = Microsoft::WRL::Make<Activation>();
            if (!activation)
                return E_OUTOFMEMORY;
            hr = activation->Open(target.Id, stop, process.get(), client);
        } else {
            hr = OpenOutput(*enumerator.Get(), id, client);
        }
        if (hr == S_FALSE)
            return S_OK;

        PcmConverter converter;
        if (SUCCEEDED(hr))
            hr = InitializeClient(*client.Get(), target.Id != 0, converter);

        Handle ready;
        ComPtr<IAudioCaptureClient> capture;
        if (SUCCEEDED(hr)) {
            ready.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
            if (!ready)
                hr = HRESULT_FROM_WIN32(GetLastError());
        }
        if (SUCCEEDED(hr))
            hr = client->SetEventHandle(ready.get());
        if (SUCCEEDED(hr))
            hr = client->GetService(IID_PPV_ARGS(capture.GetAddressOf()));
        if (SUCCEEDED(hr))
            hr = client->Start();

        bool switchedDefault = false;
        if (SUCCEEDED(hr)) {
            if (connectedOnce)
                recognizer.NotifyDiscontinuity();
            connectedOnce = true;
            consecutiveFailures = 0;
            status = S_OK;
            bool receivedPacket = false;
            // Up to when the recognizer has been given audio or silence.
            auto delivered = std::chrono::steady_clock::now();

            HANDLE events[4]{};
            DWORD count = 0;
            events[count++] = stop;
            events[count++] = ready.get();
            const DWORD processIndex = process ? count++ : static_cast<DWORD>(-1);
            if (process)
                events[processIndex] = process.get();
            const DWORD defaultIndex = watcher ? count++ : static_cast<DWORD>(-1);
            if (watcher)
                events[defaultIndex] = watcher->Event();

            while (SUCCEEDED(hr)) {
                const DWORD wait = WaitForMultipleObjects(count, events, FALSE, WaitMs);
                if (wait == WAIT_OBJECT_0)
                    break;
                if (process && wait == WAIT_OBJECT_0 + processIndex) {
                    hr = HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
                    break;
                }
                if (watcher && wait == WAIT_OBJECT_0 + defaultIndex) {
                    switchedDefault = true;
                    break;
                }
                if (wait == WAIT_OBJECT_0 + 1) {
                    hr = Drain(*capture.Get(), converter, recognizer, stop, receivedPacket);
                    delivered = std::chrono::steady_clock::now();
                } else if (wait == WAIT_TIMEOUT) {
                    // Loopback can stop delivering packets when playback goes idle.
                    // Give Whisper the silence it needs to finalize a trailing line.
                    UINT32 frames = 0;
                    hr = capture->GetNextPacketSize(&frames);
                    const auto now = std::chrono::steady_clock::now();
                    if (SUCCEEDED(hr) && frames) {
                        hr = Drain(*capture.Get(), converter, recognizer, stop, receivedPacket);
                    } else if (SUCCEEDED(hr)) {
                        converter.Reset();
                        // As much as really passed: a wait takes longer than WaitMs,
                        // and the time stamps would fall behind.
                        const auto passed = std::chrono::duration_cast<std::chrono::microseconds>(now - delivered).count();
                        PushSilentFrames(static_cast<UINT32>(
                            std::clamp<long long>(passed, 0, MaxSilenceUs) * SampleRate / 1000000), recognizer);
                    }
                    delivered = now;
                } else {
                    hr = HRESULT_FROM_WIN32(GetLastError());
                }
            }
            client->Stop();
        }
        capture.Reset();
        client.Reset();
        ready.reset();

        if (WaitForSingleObject(stop, 0) != WAIT_TIMEOUT)
            return S_OK;
        if (switchedDefault) {
            status = S_FALSE;
            continue;
        }
        if (SUCCEEDED(hr))
            return S_OK;
        if (!IsRecoverableError(hr))
            return hr;
        if (process && WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
            return HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);

        ++consecutiveFailures;
        if (!connectedOnce && consecutiveFailures >= 5)
            return hr;

        status = S_FALSE;
        const DWORD backoffMs = (std::min)(DWORD(1000), DWORD(250) * static_cast<DWORD>(consecutiveFailures));
        HANDLE waitHandles[3]{};
        DWORD waitCount = 0;
        waitHandles[waitCount++] = stop;
        if (process)
            waitHandles[waitCount++] = process.get();
        if (watcher)
            waitHandles[waitCount++] = watcher->Event();
        const DWORD wait = WaitForMultipleObjects(waitCount, waitHandles, FALSE, backoffMs);
        if (wait == WAIT_OBJECT_0)
            return S_OK;
        if (process && wait == WAIT_OBJECT_0 + 1)
            return HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
    }
    return S_OK;
}
}

bool SupportsProcessLoopback()
{
    // GetVersionEx depends on the application's compatibility manifest.
    using GetVersion = LONG (WINAPI*)(OSVERSIONINFOW*);
    const auto module = GetModuleHandleW(L"ntdll.dll");
    const auto version = module
        ? reinterpret_cast<GetVersion>(GetProcAddress(module, "RtlGetVersion")) : nullptr;
    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    return version && version(&info) == 0 && info.dwBuildNumber >= 20348;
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

HRESULT Loopback::Start(std::wstring deviceId, Recognizer& recognizer, AudioProcess target)
{
    Stop();
    m_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_stop)
        return HRESULT_FROM_WIN32(GetLastError());
    m_status = S_FALSE;
    try {
        m_thread = std::thread([this, id = std::move(deviceId), target, &recognizer] {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(hr)) {
                hr = Capture(id, target, recognizer, m_stop, m_status);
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
