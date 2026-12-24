#pragma once

#include "AudioPlayingDetector.h"
#include <chrono>
#include <pulse/pulseaudio.h>

namespace WallpaperEngine::Audio::Drivers::Detectors {
class PulseAudioPlayingDetector final : public AudioPlayingDetector {
public:
    explicit PulseAudioPlayingDetector (
	Application::ApplicationContext& appContext, const Render::Drivers::Detectors::FullScreenDetector&
    );
    ~PulseAudioPlayingDetector () override;

    void update () override;

private:
    /** Opens a new connection to the sound server, dropping the old one */
    void connect ();

    pa_mainloop* m_mainloop = nullptr;
    pa_mainloop_api* m_mainloopApi = nullptr;
    pa_context* m_context = nullptr;
    std::chrono::steady_clock::time_point m_lastConnect;
};
} // namespace WallpaperEngine::Audio::Drivers::Detectors
