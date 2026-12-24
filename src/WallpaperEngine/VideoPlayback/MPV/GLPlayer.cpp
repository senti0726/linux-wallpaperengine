#include "GLPlayer.h"

#include <algorithm>
#include <cmath>

#include "WallpaperEngine/Logging/Log.h"

#include <mpv/render_gl.h>
#include <mpv/stream_cb.h>

using namespace WallpaperEngine::VideoPlayback::MPV;

void* get_proc_address (void* ctx, const char* name) {
    return static_cast<GLPlayer*> (ctx)->getContext ().getDriver ().getProcAddress (name);
}

GLPlayer::GLPlayer (
    RenderContext& context, GLuint outputTexture, const std::filesystem::path& file, const int64_t baseWidth,
    const int64_t baseHeight, const GLuint fbo
) : ContextAware (context), m_outputTexture (outputTexture), m_width (baseWidth), m_height (baseHeight) {
    this->m_fbo = fbo;
    this->m_doWeOwnFramebuffer = this->m_fbo == GL_NONE;

    this->prepareGL ();
    this->setSource (file);
}

GLPlayer::GLPlayer (
    RenderContext& context, const GLuint outputTexture, MemoryStreamProtocolUniquePtr stream, const int64_t baseWidth,
    const int64_t baseHeight, const GLuint fbo
) : ContextAware (context), m_outputTexture (outputTexture), m_width (baseWidth), m_height (baseHeight) {
    this->m_fbo = fbo;
    this->m_doWeOwnFramebuffer = this->m_fbo == GL_NONE;

    this->prepareGL ();
    this->setSource (std::move (stream));
}

GLPlayer::~GLPlayer () {
    // clean up any kept resources
    this->stop ();

    // only clean up framebuffer if we own it
    if (this->m_doWeOwnFramebuffer) {
	// free gl resources too
	glDeleteFramebuffers (1, &this->m_fbo);
    }
}

void GLPlayer::incrementUsageCount () {
    this->m_usageCount++;

    if (this->m_usageCount == 1) {
	this->play ();
    }
}

void GLPlayer::decrementUsageCount () {
    if (this->m_usageCount == 0) {
	sLog.exception ("GLPlayer usage count would underflow");
    }

    this->m_usageCount--;

    if (this->m_usageCount == 0) {
	this->stop ();
    }
}

void GLPlayer::setUntimed () {
    if (this->m_handle) {
	sLog.exception ("Cannot set untimed mode after playback has started");
    }

    this->m_untimed = true;
}

void GLPlayer::clearUntimed () {
    if (this->m_handle) {
	sLog.exception ("Cannot set untimed mode after playback has started");
    }

    this->m_untimed = false;
}

void GLPlayer::setCropAspect (double aspect) {
    if (this->m_handle) {
	sLog.exception ("Cannot set the crop after playback has started");
    }

    this->m_cropAspect = aspect;
}

void GLPlayer::setMuted () {
    this->m_muted = true;

    if (this->m_handle) {
	mpv_set_property_string (this->m_handle, "mute", "yes");
    }
}

void GLPlayer::clearMuted () {
    this->m_muted = false;

    if (this->m_handle) {
	mpv_set_property_string (this->m_handle, "mute", "no");
    }
}

void GLPlayer::setVolume (double volume) {
    this->m_volume = volume;

    if (this->m_handle) {
	mpv_set_property (this->m_handle, "volume", MPV_FORMAT_DOUBLE, &this->m_volume);
    }
}

void GLPlayer::setPaused () {
    this->m_paused = true;

    if (this->m_handle) {
	mpv_set_property_string (this->m_handle, "pause", "yes");
    }
}

void GLPlayer::clearPaused () {
    this->m_paused = false;

    if (this->m_handle) {
	mpv_set_property_string (this->m_handle, "pause", "no");
    }
}

void GLPlayer::setFrameLocked (double secondsPerFrame) {
    if (this->m_handle) {
	sLog.exception ("Cannot set frame-locked mode after playback has started");
    }

    if (secondsPerFrame <= 0.0) {
	sLog.exception ("Frame-locked mode needs a positive step");
    }

    this->m_frameLocked = true;
    this->m_frameLockStep = secondsPerFrame;
    // locked playback drives itself, so it must not also free-run
    this->m_untimed = false;
    this->m_paused = true;
}

void GLPlayer::advanceFrameLock () const {
    // the container's fps is only known once the first frame has been decoded
    if (this->m_frameLockFps <= 0.0) {
	double fps = 0.0;

	if (mpv_get_property (this->m_handle, "container-fps", MPV_FORMAT_DOUBLE, &fps) < 0 || fps <= 0.0) {
	    // nothing to step against yet, try again on the next frame
	    return;
	}

	this->m_frameLockFps = fps;
    }

    this->m_frameLockSlots++;

    // step until the video has caught up with the scene clock. when the recording fps is higher
    // than the container's this steps on some frames and not others, which is exactly the
    // duplication a real player would do.
    //
    // The video time is slots * step, not a running sum of step: summing 1/120 a few hundred times
    // lands a hair under k/60, the floor picks frame k-1, and a 120 fps render's even frames stopped
    // matching a 60 fps render of the same scene 74 frames in. The epsilon keeps an exact k/60 at k.
    const auto target = static_cast<int64_t> (
	std::floor (static_cast<double> (this->m_frameLockSlots) * this->m_frameLockStep * this->m_frameLockFps + 1e-6)
    );

    // one step at a time, waiting for each to finish before the scene draws the texture.
    //
    // Looping is done here, not by mpv. With loop=inf a frame-step from the second-to-last frame
    // lands on frame 0, so the last frame was never shown: a 1199-frame video cycled in 1198
    // (2026-10-27, 3326873240). Wallpaper Engine shows every frame and then holds the last one
    // for one more frame before it starts over: its 1199-frame video repeats every 1200 frames
    // (the Windows reference repeats bit-exactly every 20.0 s). So mpv runs with keep-open, and
    // once a step reaches the end the last frame is held for one step, then playback seeks to 0.
    static const char* step[] = { "frame-step", nullptr };
    static const char* rewind[] = { "seek", "0", "absolute+exact", nullptr };

    while (this->m_frameLockStepped < target) {
	this->m_frameLockStepped++;

	if (this->m_frameLockHolding) {
	    this->m_frameLockHolding = false;
	    this->m_frameLockAtEnd = false;
	    this->frameLockCommand (rewind);
	    continue;
	}

	if (this->m_frameLockAtEnd) {
	    this->m_frameLockHolding = true;
	    continue;
	}

	this->frameLockCommand (step);

	int eof = 0;

	if (mpv_get_property (this->m_handle, "eof-reached", MPV_FORMAT_FLAG, &eof) >= 0 && eof) {
	    this->m_frameLockAtEnd = true;
	}
    }
}

void GLPlayer::frameLockCommand (const char** command) const {
    // the command must be async: a step only completes once its frame has been displayed, and
    // display happens in mpv_render_context_render, so blocking on it deadlocks; draw while
    // waiting instead. Firing steps without waiting (as this used to) let the scene sample the
    // texture before the step landed, so a 30 fps recording of a 60 fps video showed each
    // picture twice.
    //
    // It is done once a drawn frame has moved the playback position. Neither the command reply
    // nor MPV_RENDER_UPDATE_FRAME proves that on its own: both were seen to fire with the old
    // picture still current, which left exact duplicates in recordings (58 in a 1260-frame render)
    double before = -1.0;
    mpv_get_property (this->m_handle, "time-pos", MPV_FORMAT_DOUBLE, &before);

    if (mpv_command_async (this->m_handle, 0, command) < 0) {
	return;
    }

    // a 4K frame decodes in milliseconds; the timeout only guards against a stuck decoder
    for (int tries = 0; tries < 2000; tries++) {
	this->handleEvent (mpv_wait_event (this->m_handle, 0.005));

	if (!(mpv_render_context_update (this->m_renderContext) & MPV_RENDER_UPDATE_FRAME)) {
	    continue;
	}

	this->drawFrame ();

	double after = -1.0;

	if (mpv_get_property (this->m_handle, "time-pos", MPV_FORMAT_DOUBLE, &after) >= 0 && after != before) {
	    break;
	}
    }
}

void GLPlayer::handleEvent (const mpv_event* event) const {
    if (event == nullptr || event->event_id != MPV_EVENT_VIDEO_RECONFIG) {
	return;
    }

    int64_t width, height;

    if (mpv_get_property (this->m_handle, "dwidth", MPV_FORMAT_INT64, &width) < 0) {
	return;
    }

    if (mpv_get_property (this->m_handle, "dheight", MPV_FORMAT_INT64, &height) < 0) {
	return;
    }

    if (width < 0 || height < 0) {
	return;
    }

    if (this->m_cropAspect > 0.0 && width > 0 && height > 0) {
	if (static_cast<double> (width) / static_cast<double> (height) <= this->m_cropAspect) {
	    height = std::max<int64_t> (1, static_cast<int64_t> (width / this->m_cropAspect));
	} else {
	    width = std::max<int64_t> (1, static_cast<int64_t> (height * this->m_cropAspect));
	}
    }

    this->m_width = width;
    this->m_height = height;
    // reconfigure the texture
    glBindTexture (GL_TEXTURE_2D, this->m_outputTexture);
    glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, this->m_width, this->m_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
}

void GLPlayer::render () const {
    // rendering should only happen if the texture is in use
    if (this->m_handle == nullptr) {
	return;
    }

    if (this->m_frameLocked) {
	this->advanceFrameLock ();
    }

    // read all the events available
    while (true) {
	const mpv_event* event = mpv_wait_event (this->m_handle, 0);

	if (event == nullptr || event->event_id == MPV_EVENT_NONE) {
	    break;
	}

	this->handleEvent (event);
    }

    this->drawFrame ();
}

void GLPlayer::drawFrame () const {
    // render the next
    glViewport (0, 0, this->m_width, this->m_height);

    mpv_opengl_fbo fbo { static_cast<int> (this->m_fbo), static_cast<int> (this->m_width),
			 static_cast<int> (this->m_height), GL_RGBA8 };

    // no need to flip as it'll be handled by the wallpaper rendering code
    int flip_y = 0;

    mpv_render_param params[] = { { MPV_RENDER_PARAM_OPENGL_FBO, &fbo },
				  { MPV_RENDER_PARAM_FLIP_Y, &flip_y },
				  { MPV_RENDER_PARAM_INVALID, nullptr } };

    mpv_render_context_render (this->m_renderContext, params);
}

int GLPlayer::getWidth () const { return this->m_width; }
int GLPlayer::getHeight () const { return this->m_height; }

void GLPlayer::prepareGL () {
    if (!this->m_doWeOwnFramebuffer || this->m_fbo != GL_NONE) {
	return;
    }

    glGenFramebuffers (1, &this->m_fbo);
    glBindFramebuffer (GL_FRAMEBUFFER, this->m_fbo);
    glBindTexture (GL_TEXTURE_2D, this->m_outputTexture);
    // reset texture's contents
    glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, this->m_width, this->m_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    constexpr GLenum drawBuffers[1] = { GL_COLOR_ATTACHMENT0 };
    glFramebufferTexture2D (GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, this->m_outputTexture, 0);
    glDrawBuffers (1, drawBuffers);

    // ensure first framebuffer is okay
    if (glCheckFramebufferStatus (GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
	sLog.exception ("Framebuffers are not properly set");
    }

    // clear the framebuffer
    glClear (GL_COLOR_BUFFER_BIT);
}

void GLPlayer::init () {
    this->m_handle = mpv_create ();

    if (this->m_handle == nullptr) {
	sLog.exception ("Cannot create mpv context for video texture");
    }

    // setup mpv options for playback
    mpv_set_option_string (this->m_handle, "terminal", "yes");
#if NDEBUG
    mpv_set_option_string (this->m_handle, "msg-level", "all=status,statusline=no");
#else
    mpv_set_option_string (this->m_handle, "msg-level", "all=v");
#endif
    mpv_set_option_string (this->m_handle, "input-cursor", "no");
    mpv_set_option_string (this->m_handle, "cursor-autohide", "no");
    mpv_set_option_string (this->m_handle, "config", "no");
    mpv_set_option_string (this->m_handle, "fbo-format", "rgba8");
    mpv_set_option_string (this->m_handle, "vo", "libmpv");
    mpv_set_option_string (this->m_handle, "profile", "fast");
    mpv_set_option_string (this->m_handle, "untimed", this->m_untimed ? "yes" : "no");

    // the output has the cut's shape (handleEvent), and panscan fills it instead of adding bars
    if (this->m_cropAspect > 0.0) {
	mpv_set_option_string (this->m_handle, "panscan", "1.0");
	mpv_set_option_string (this->m_handle, "background", "none");
    }

    if (mpv_initialize (this->m_handle) < 0) {
	sLog.exception ("Could not initialize mpv context");
    }

    // ensure video is muted and plays in a loop (frame-locked playback loops itself, see
    // advanceFrameLock, and needs the last frame to stay up at the end)
    mpv_set_property_string (this->m_handle, "hwdec", "auto");
    mpv_set_property_string (this->m_handle, "loop", this->m_frameLocked ? "no" : "inf");
    mpv_set_property_string (this->m_handle, "keep-open", this->m_frameLocked ? "always" : "no");
    mpv_set_property (this->m_handle, "volume", MPV_FORMAT_DOUBLE, &this->m_volume);

    // initialize gl context for mpv
    mpv_opengl_init_params gl_init_params { get_proc_address, this };
    mpv_render_param params[] { { MPV_RENDER_PARAM_API_TYPE, const_cast<char*> (MPV_RENDER_API_TYPE_OPENGL) },
				{ MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl_init_params },
				{ MPV_RENDER_PARAM_INVALID, nullptr } };

    if (mpv_render_context_create (&this->m_renderContext, this->m_handle, params) < 0) {
	sLog.exception ("Failed to initialize MPV's GL context");
    }

    // mute the video if required
    mpv_set_property_string (this->m_handle, "mute", this->m_muted ? "yes" : "no");
    // ensure play/pause status is respected too
    mpv_set_property_string (this->m_handle, "pause", this->m_paused ? "yes" : "no");
}

void GLPlayer::setSource (const std::filesystem::path& file) { this->m_file = file; }

void GLPlayer::setSource (MemoryStreamProtocolUniquePtr source) { this->m_stream = std::move (source); }

void GLPlayer::play () {
    if (this->m_handle != nullptr) {
	sLog.exception ("Cannot play the same GLPlayer twice");
    }

    if (!this->m_file.has_value () && !this->m_stream.has_value ()) {
	sLog.exception ("Cannot play a GLPlayer without a source");
    }

    this->init ();

    if (this->m_file.has_value ()) {
	// build the path to the video file
	const char* command[] = { "loadfile", this->m_file.value ().c_str (), nullptr };

	if (mpv_command (this->m_handle, command) < 0) {
	    sLog.exception ("Cannot load video to play");
	}
    } else if (this->m_stream) {
	this->m_stream.value ()->registerReadCallback (this->m_handle);

	// start playing the video
	const char* command[] = { "loadfile", "buffer://", nullptr };

	if (mpv_command (this->m_handle, command) < 0) {
	    sLog.exception ("Cannot load video texture to play");
	}
    }
}

void GLPlayer::stop () {
    // clean up mpv and get it ready to start again at some point
    if (this->m_renderContext) {
	mpv_render_context_free (this->m_renderContext);
	this->m_renderContext = nullptr;
    }

    if (this->m_handle) {
	mpv_terminate_destroy (this->m_handle);
	this->m_handle = nullptr;
    }
}