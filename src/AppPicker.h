#pragma once

#include "Loopback.h"

struct AudioApp {
    AudioProcess Process;
    std::wstring Name;
    std::wstring Title;
    std::wstring Path;
};

bool PickAudioApp(HWND owner, HINSTANCE instance, AudioApp& target);
AudioApp FindAudioApp(const std::wstring& path, const std::wstring& title);
bool IsAudioAppRunning(const AudioApp& app);
