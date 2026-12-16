#pragma once
#include <windows.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

class Recognizer;

struct OutputDevice {
    std::wstring Id, Name;
};

HRESULT ListOutputs(std::vector<OutputDevice>& outputs);

struct AudioProcess {
    DWORD Id = 0;
    FILETIME Created{};
};

bool SupportsProcessLoopback();

class Loopback {
public:
    ~Loopback();
    HRESULT Start(std::wstring deviceId, Recognizer& recognizer, AudioProcess target = {});
    void Stop();
    HRESULT Status() const { return m_status.load(); }

private:
    std::atomic<HRESULT> m_status{S_FALSE};
    HANDLE m_stop = nullptr;
    std::thread m_thread;
};
