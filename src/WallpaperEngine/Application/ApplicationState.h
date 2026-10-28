#pragma once

#include "ApplicationContext.h"

#include <cstdint>
#include <string>

#include <glm/vec4.hpp>

namespace WallpaperEngine::Application {
/**
 * Represents current application state
 */
class ApplicationState {
public:
    struct {
	bool keepRunning;
    } general {};

    struct {
	bool enabled;
	int volume;
    } audio {};

    struct {
	bool enabled;
    } mouse {};

    /**
     * Overlay mode (--control-stdin): what the controller (the Quickshell wallpaper) last asked for
     */
    struct {
	/** nothing renders, the last frame stays up */
	bool paused = false;
	/** pause once a frame at opacity 0 is up (hide) */
	bool pauseWhenClear = false;
	/** output opacity ramps from -> to over [rampStart, rampStart + rampDuration], steady-clock seconds */
	float opacityFrom = 1.0f;
	float opacityTo = 1.0f;
	double rampStart = 0.0;
	double rampDuration = 0.0;
	/** live grade, a 4096x64 LUT png (Quickshell's luts/), empty = off; serial bumps on every change */
	std::string grade;
	uint32_t gradeSerial = 0;
	/** after the grade, mix towards rgb by a (the wallpaper's dim knob) */
	glm::vec4 dim = { 0.0f, 0.0f, 0.0f, 0.0f };
    } overlay {};
};
} // namespace WallpaperEngine::Application