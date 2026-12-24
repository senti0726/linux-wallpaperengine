#pragma once

#include "MemoryStreamProtocol.h"
#include "WallpaperEngine/Render/RenderContext.h"

#include <GL/glew.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include <string>

namespace WallpaperEngine::VideoPlayback::MPV {
class GLPlayer : public Helpers::ContextAware {
    friend struct MemoryStreamProtocol;

public:
    GLPlayer (
	RenderContext& context, GLuint outputTexture, const std::filesystem::path& file, int64_t baseWidth,
	int64_t baseHeight, GLuint fbo = GL_NONE
    );
    GLPlayer (
	RenderContext& context, GLuint outputTexture, MemoryStreamProtocolUniquePtr stream, int64_t baseWidth,
	int64_t baseHeight, GLuint fbo = GL_NONE
    );
    ~GLPlayer () override;

    /**
     * Increments the usage count of the player
     *
     * Directly controls playback, only started when at least one thing is using it
     * Initializes mpv if needed and starts playback
     */
    void incrementUsageCount ();
    /**
     * Decrements the usage count of the player
     *
     * Directly controls playback, only stopped when nothing is using it
     * De-initializes mpv if needed
     */
    void decrementUsageCount ();

    void setUntimed ();
    void clearUntimed ();
    /**
     * Locks playback to the caller's clock instead of the wall clock.
     *
     * Normally a video texture decodes in real time, which is correct on a live desktop. While
     * recording, though, scene time advances one frame at a time and a 4K frame takes far longer
     * than 1/fps to render and encode, so a wall-clock video races ahead of the scene. In locked
     * mode the player is paused and stepped forward by exactly secondsPerFrame of video for every
     * render () call, so the video advances at the same rate as everything else in the scene.
     */
    void setFrameLocked (double secondsPerFrame);
    /** cuts every frame to this width / height, centred, instead of showing all of it. Before playback only */
    void setCropAspect (double aspect);
    void setMuted ();
    void clearMuted ();
    void setVolume (double volume);
    void setPaused ();
    void clearPaused ();

    void render () const;

    /** Steps the paused video forward to match the caller's clock. Only used in frame-locked mode. */
    void advanceFrameLock () const;
    void frameLockCommand (const char** command) const;
    /** handles one mpv event, resizing the output texture on a video reconfig */
    void handleEvent (const mpv_event* event) const;
    /** draws mpv's current frame into the output texture */
    void drawFrame () const;

    int getWidth () const;
    int getHeight () const;

private:
    void prepareGL ();
    void init ();
    void play ();
    void setSource (MemoryStreamProtocolUniquePtr source);
    void setSource (const std::filesystem::path& file);
    void stop ();

protected:
    bool m_doWeOwnFramebuffer;
    GLuint m_outputTexture;
    GLuint m_fbo = GL_NONE;
    mutable int64_t m_width;
    mutable int64_t m_height;
    mpv_handle* m_handle = nullptr;
    mpv_render_context* m_renderContext = nullptr;
    double m_volume = 0.0f;
    bool m_muted = false;
    bool m_untimed = false;
    bool m_paused = false;
    bool m_frameLocked = false;
    double m_frameLockStep = 0.0;
    double m_cropAspect = 0.0;
    /** render () calls so far; the video time is this times m_frameLockStep */
    mutable int64_t m_frameLockSlots = 0;
    /** video frames already stepped through, so we only step when the clock crosses a frame */
    mutable int64_t m_frameLockStepped = 0;
    /** fps reported by the container, resolved lazily once decoding has started */
    mutable double m_frameLockFps = 0.0;
    /** the last frame is on screen (mpv reported eof), so the next step loops instead */
    mutable bool m_frameLockAtEnd = false;
    /** the last frame has been shown for its extra slot; the next step seeks back to 0 */
    mutable bool m_frameLockHolding = false;
    std::optional<std::filesystem::path> m_file;
    std::optional<MemoryStreamProtocolUniquePtr> m_stream;
    uint32_t m_usageCount = 0;
};

using GLPlayerUniquePtr = std::unique_ptr<GLPlayer>;
using GLPlayerSharedPtr = std::shared_ptr<GLPlayer>;
};
