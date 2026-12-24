#include "PulseAudioPlayingDetector.h"
#include "WallpaperEngine/Logging/Log.h"

#include <unistd.h>

namespace WallpaperEngine::Audio::Drivers::Detectors {
void sinkInputInfoCallback (pa_context* context, const pa_sink_input_info* info, int eol, void* userdata) {
    auto* detector = static_cast<PulseAudioPlayingDetector*> (userdata);

    if (info == nullptr) {
	return;
    }

    if (info->proplist == nullptr) {
	return;
    }

    // get processid
    const char* value = pa_proplist_gets (info->proplist, PA_PROP_APPLICATION_PROCESS_ID);

    if (value && strtol (value, nullptr, 10) != getpid () && pa_cvolume_avg (&info->volume) != PA_VOLUME_MUTED) {
	detector->setIsPlaying (true);
    }
}

void defaultSinkInfoCallback (pa_context* context, const pa_server_info* info, void* userdata) {
    if (info == nullptr) {
	return;
    }

    if (pa_operation* op = pa_context_get_sink_input_info_list (context, sinkInputInfoCallback, userdata)) {
	pa_operation_unref (op);
    }
}

PulseAudioPlayingDetector::PulseAudioPlayingDetector (
    Application::ApplicationContext& appContext,
    const Render::Drivers::Detectors::FullScreenDetector& fullscreenDetector
) : AudioPlayingDetector (appContext, fullscreenDetector) {
    this->m_mainloop = pa_mainloop_new ();
    this->m_mainloopApi = pa_mainloop_get_api (this->m_mainloop);
    this->connect ();

    // wait for the sound server's answer; without one update () keeps trying
    while (PA_CONTEXT_IS_GOOD (pa_context_get_state (this->m_context))
	   && pa_context_get_state (this->m_context) != PA_CONTEXT_READY) {
	if (pa_mainloop_iterate (this->m_mainloop, 1, nullptr) < 0) {
	    break;
	}
    }

    if (pa_context_get_state (this->m_context) != PA_CONTEXT_READY) {
	sLog.error ("Cannot connect to the sound server, automute is off until it answers");
    }
}

void PulseAudioPlayingDetector::connect () {
    if (this->m_context) {
	pa_context_disconnect (this->m_context);
	pa_context_unref (this->m_context);
    }

    this->m_lastConnect = std::chrono::steady_clock::now ();
    this->m_context = pa_context_new (this->m_mainloopApi, "wallpaperengine");
    pa_context_connect (this->m_context, nullptr, PA_CONTEXT_NOFLAGS, nullptr);
}

PulseAudioPlayingDetector::~PulseAudioPlayingDetector () {
    if (this->m_context) {
	pa_context_disconnect (this->m_context);
	pa_context_unref (this->m_context);
    }

    if (this->m_mainloop) {
	pa_mainloop_free (this->m_mainloop);
    }
}

void PulseAudioPlayingDetector::update () {
    if (!this->getApplicationContext ().settings.audio.automute) {
	return this->setIsPlaying (false);
    }
    if (this->getFullscreenDetector ().anythingFullscreen ()) {
	return this->setIsPlaying (true);
    }

    // reset playing state
    this->setIsPlaying (false);

    // the sound server went away (a restart), or never was there: try again every few seconds, without waiting
    if (pa_context_get_state (this->m_context) != PA_CONTEXT_READY) {
	if (!PA_CONTEXT_IS_GOOD (pa_context_get_state (this->m_context))
	    && std::chrono::steady_clock::now () - this->m_lastConnect > std::chrono::seconds (5)) {
	    this->connect ();
	}
	pa_mainloop_iterate (this->m_mainloop, 0, nullptr);
	return;
    }

    // start discovery of sinks
    pa_operation* op = pa_context_get_server_info (this->m_context, defaultSinkInfoCallback, this);

    if (op == nullptr) {
	return;
    }

    // wait until all the operations are done
    while (pa_operation_get_state (op) == PA_OPERATION_RUNNING) {
	if (pa_mainloop_iterate (this->m_mainloop, 1, nullptr) < 0) {
	    break;
	}
    }

    pa_operation_unref (op);
}
} // namespace WallpaperEngine::Audio::Drivers::Detectors