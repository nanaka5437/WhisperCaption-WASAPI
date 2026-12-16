#include "Loopback.h"
#include "Recognizer.h"

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <memory>
#include <algorithm>
#include <array>
#include <utility>

namespace {
using Microsoft::WRL::ComPtr;
struct CloseHandleOnExit {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;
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

HRESULT OpenOutput(const std::wstring& id, ComPtr<IAudioClient>& client)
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
    return device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER,
        nullptr, reinterpret_cast<void**>(client.GetAddressOf()));
}

class Activation final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    IActivateAudioInterfaceCompletionHandler, Microsoft::WRL::FtmBase> {
public:
    HRESULT Open(DWORD pid, HANDLE stop, HANDLE process, ComPtr<IAudioClient>& client)
    {
        m_ready.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!m_ready)
            return HRESULT_FROM_WIN32(GetLastError());
        m_params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        m_params.ProcessLoopbackParams.TargetProcessId = pid;
        m_params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
        m_variant.vt = VT_BLOB;
        m_variant.blob.cbSize = sizeof(m_params);
        m_variant.blob.pBlobData = reinterpret_cast<BYTE*>(&m_params);
        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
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
    Handle m_ready;
    AUDIOCLIENT_ACTIVATION_PARAMS m_params{};
    PROPVARIANT m_variant{};
};

HRESULT Capture(const std::wstring& id, AudioProcess target, Recognizer& recognizer,
    HANDLE stop, std::atomic<HRESULT>& status)
{
    Handle process;
    ComPtr<IAudioClient> client;
    HRESULT hr;
    if (target.Id) {
        process.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, target.Id));
        if (!process)
            return HRESULT_FROM_WIN32(GetLastError());
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!GetProcessTimes(process.get(), &created, &exited, &kernel, &user))
            return HRESULT_FROM_WIN32(GetLastError());
        if (CompareFileTime(&created, &target.Created) != 0)
            return HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
        const auto activation = Microsoft::WRL::Make<Activation>();
        if (!activation)
            return E_OUTOFMEMORY;
        hr = activation->Open(target.Id, stop, process.get(), client);
    } else {
        hr = OpenOutput(id, client);
    }
    if (hr == S_FALSE)
        return S_OK;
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
    DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    if (!target.Id)
        flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, &format, nullptr);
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
        const HANDLE events[] = {stop, ready, process.get()};
        while (SUCCEEDED(hr)) {
            const DWORD wait = WaitForMultipleObjects(process ? 3 : 2, events, FALSE, WaitMs);
            if (wait == WAIT_OBJECT_0)
                break;
            if (wait == WAIT_OBJECT_0 + 2) {
                hr = HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
                break;
            }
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
            HRESULT hr = CoInitializeEx(nullptr, target.Id ? COINIT_MULTITHREADED : COINIT_APARTMENTTHREADED);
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
