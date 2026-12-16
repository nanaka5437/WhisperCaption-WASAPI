#pragma once

#include "Loopback.h"

struct AudioApp {
    AudioProcess Process;
    std::wstring Name;
    std::wstring Title;
};

bool PickAudioApp(HWND owner, HINSTANCE instance, AudioApp& target);
