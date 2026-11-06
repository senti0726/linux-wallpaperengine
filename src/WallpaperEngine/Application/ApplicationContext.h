#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <glm/vec4.hpp>

#include "ApplicationState.h"
#include "WallpaperEngine/Data/JSON.h"

#include "../Render/TextureProvider.h"
#include "WallpaperEngine/Render/WallpaperState.h"

#include "WallpaperEngine/Data/Model/Project.h"

namespace WallpaperEngine::Application {
using namespace WallpaperEngine::Data::Assets;
/**
 * Application information as parsed off the command line arguments
 */
class ApplicationContext {
public:
    ApplicationContext (int argc, char* argv[]);

    /**
     * Parses the given argc and argv and builds settings for the app
     */
    void loadSettingsFromArgv ();

    enum WINDOW_MODE {
	/** Default window mode */
	NORMAL_WINDOW = 0,
	/** Draw to the window server desktop */
	DESKTOP_BACKGROUND = 1,
	/** Explicit window mode with specified geometry */
	EXPLICIT_WINDOW = 2,
    };

    /**
     * Wayland-only: which wlr-layer-shell layer to anchor the wallpaper surface to.
     * Different compositors treat layers differently; e.g. niri's
     * `place-within-backdrop` layer-rule only applies to BACKGROUND surfaces.
     */
    enum WAYLAND_LAYER {
	WAYLAND_LAYER_BACKGROUND = 0,
	WAYLAND_LAYER_BOTTOM = 1,
	WAYLAND_LAYER_TOP = 2,
	WAYLAND_LAYER_OVERLAY = 3,
    };

    struct PlaylistSettings {
	uint32_t delayMinutes = 60;
	std::string mode = "timer";
	std::string order = "sequential";
	bool updateOnPause = false;
	bool videoSequence = false;
    };

    struct PlaylistDefinition {
	std::string name;
	std::vector<std::filesystem::path> items;
	PlaylistSettings settings;
    };

    struct SpanGroup {
	std::vector<std::string> screens;
	std::filesystem::path background;
	WallpaperEngine::Render::WallpaperState::TextureUVsScaling scaling
	    = WallpaperEngine::Render::WallpaperState::TextureUVsScaling::DefaultUVs;
	TextureFlags clamp = TextureFlags_ClampUVs;
    };

    struct {
	/**
	 * General settings
	 */
	struct {
	    /** If the user requested a list of properties for the given background */
	    bool onlyListProperties;
	    /** If the user requested a dump of the background structure */
	    bool dumpStructure;
	    /** If the user requested the particles to be deactivated */
	    bool disableParticles;
	    /** The path to the assets folder */
	    std::filesystem::path assets;
	    /** Background to load (provided as the final argument) as fallback for multi-screen setups */
	    std::filesystem::path defaultBackground;
	    /** The backgrounds specified for different screens */
	    std::map<std::string, std::filesystem::path> screenBackgrounds;
	    /** Properties to change values for */
	    std::map<std::string, std::string> properties;
	    /** The scaling mode for different screens */
	    std::map<std::string, WallpaperEngine::Render::WallpaperState::TextureUVsScaling> screenScalings;
	    /** The clamping mode for different screens */
	    std::map<std::string, TextureFlags> screenClamps;
	    /** Playlists selected per screen */
	    std::map<std::string, PlaylistDefinition> screenPlaylists;
	    /** Playlist used in window mode */
	    std::optional<PlaylistDefinition> defaultPlaylist;
	    /** Span groups: multiple monitors sharing one stretched wallpaper */
	    std::vector<SpanGroup> spanGroups;
	} general;

	/**
	 * Render settings
	 */
	struct {
	    /** The mode to run the background in */
	    WINDOW_MODE mode;
	    /** Maximum FPS */
	    int maximumFPS;
	    /** Indicates if pausing should happen when something goes fullscreen */
	    bool pauseOnFullscreen;
	    /**
	     * Wayland-only: if true, only consider fullscreen toplevels that are also activated.
	     * Useful for compositors with "virtual" fullscreen windows (e.g. scrollable tiling).
	     */
	    bool pauseOnFullscreenOnlyWhenActive;
	    /**
	     * Wayland-only: list of app_id substrings to ignore for fullscreen pause.
	     * Example: "firefox" will match "org.mozilla.firefox".
	     */
	    std::vector<std::string> fullscreenPauseIgnoreAppIds;
	    /** Render debugging switches for scene compatibility work */
	    struct {
		bool baseOnly;
		bool noSolidFinal;
		bool passLog;
		std::optional<int> objectFilter;
		std::vector<int> skipObjects;
		std::vector<int> skipEffects;
	    } debug;

	    /**
	     * Overlay mode (the live parts over a pre-rendered video): draw only these objects and their
	     * children, everything else is set up (scripts still see it) but never drawn, and its videos never
	     * start. Empty = draw everything
	     */
	    std::vector<int> onlyObjects;
	    /** Clear to transparent and keep the scene's alpha, premultiplied, for a compositor to blend */
	    bool transparent;
	    /** transparent: the brightness (0-1) layer blend modes blend against, the video's under the overlay */
	    float backdropLuma;
	    /** Read play/pause/opacity/grade/dim/fps commands from stdin, one per line */
	    bool controlStdin;
	    /** Web wallpapers: a JSON file handed to wallpaperPropertyListener.applyUserProperties on load */
	    std::string webProperties;
	    /** Size of a "shape": "quad" object that has no "size" (before its scale). WE's default is unknown;
	     * 3072x3072 is fitted on 3366554210's radial light shafts against an OBS recording of WE */
	    glm::vec2 shapeQuadSize;

	    struct {
		/** The window size used in explicit window */
		glm::ivec4 geometry;
		TextureFlags clamp;
		WallpaperEngine::Render::WallpaperState::TextureUVsScaling scalingMode;
	    } window;

	    struct {
		/** Which wlr-layer-shell layer to use for desktop backgrounds */
		WAYLAND_LAYER layer;
	    } wayland;
	} render;

	/**
	 * Audio settings
	 */
	struct {
	    /** If the audio system is enabled */
	    bool enabled;
	    /** Sound volume (0-128) */
	    int volume;
	    /** If the audio must be muted if something else is playing sound */
	    bool automute;
	    /** If audio processing can be enabled or not */
	    bool audioprocessing;
	} audio;

	/**
	 * Mouse input settings
	 */
	struct {
	    /** If the mouse movement is enabled */
	    bool enabled;
	    /** If the mouse parallax should be disabled */
	    bool disableparallax;
	    /** WE's resting parallax layout: root origins pushed out from the centre by depth x amount */
	    bool parallaxRest;
	} mouse;

	/**
	 * Screenshot settings
	 */
	struct {
	    /** If an screenshot should be taken */
	    bool take;
	    /** The frames to wait until the screenshot is taken */
	    uint32_t delay;
	    /** The path to where the screenshot must be saved */
	    std::filesystem::path path;
	} screenshot;

	/**
	 * Recording settings
	 */
	struct {
	    /** If the background should be recorded to a video file */
	    bool record;
	    /** The frames to wait before recording starts, gives decoders time to warm up */
	    uint32_t delay;
	    /** How many seconds of video to record */
	    uint32_t duration;
	    /** The path to where the video must be saved */
	    std::filesystem::path path;
	} recording;
    } settings = {
        .general = {
            .onlyListProperties = false,
            .dumpStructure = false,
            .assets = "",
            .defaultBackground = "",
            .screenBackgrounds = {},
            .properties = {},
            .screenScalings = {},
            .screenClamps = {},
            .screenPlaylists = {},
            .defaultPlaylist = std::nullopt,
            .spanGroups = {},
        },
        .render = {
            .mode = NORMAL_WINDOW,
            .maximumFPS = 30,
            .pauseOnFullscreen = true,
            .pauseOnFullscreenOnlyWhenActive = false,
            .fullscreenPauseIgnoreAppIds = {},
            .debug = {
                .baseOnly = false,
                .noSolidFinal = false,
	                .passLog = false,
	                .objectFilter = std::nullopt,
	                .skipObjects = {},
	                .skipEffects = {},
	            },
            .onlyObjects = {},
            .transparent = false,
            .backdropLuma = 0.15f,
            .controlStdin = false,
            .webProperties = "",
            .shapeQuadSize = {3072.0f, 3072.0f},
            .window = {
                .geometry = {},
                .clamp = TextureFlags_ClampUVs,
                .scalingMode = WallpaperEngine::Render::WallpaperState::TextureUVsScaling::DefaultUVs,
            },
            .wayland = {
                .layer = WAYLAND_LAYER_BOTTOM,
            },
        },
        .audio = {
            .enabled = true,
            .volume = 15,
            .automute = true,
            .audioprocessing = true,
        },
        .mouse = {
            .enabled = true,
            .disableparallax = false,
            .parallaxRest = false,
        },
        .screenshot = {
            .take = false,
            .delay = 5,
            .path = "",
        },
        .recording = {
            .record = false,
            .delay = 30,
            .duration = 10,
            .path = "",
        },
    };

    ApplicationState state;

    [[nodiscard]] int getArgc () const;
    [[nodiscard]] char** getArgv () const;

private:
    /** Program argument count on startup */
    int m_argc;
    /** Program arguments on startup */
    char** m_argv;

    /**
     * Validates the assets folder and ensures a valid one is present
     */
    void validateAssets ();

    /**
     * Validates the screenshot settings
     */
    void validateScreenshot () const;

    /**
     * Validates the recording settings
     */
    void validateRecording () const;

    /**
     * Validates a background parameter and returns the real bgIdOrPath to it
     *
     * @param bgIdOrPath
     * @return
     */
    static std::filesystem::path translateBackground (const std::string& bgIdOrPath);

    void loadPlaylistsFromConfig ();
    std::filesystem::path resolvePlaylistItemPath (const std::string& raw) const;
    std::filesystem::path configFilePath () const;
    std::optional<WallpaperEngine::Data::JSON::JSON> parseConfigJson (const std::filesystem::path& path) const;
    PlaylistSettings parsePlaylistSettings (const WallpaperEngine::Data::JSON::JSON& playlistJson) const;
    std::vector<std::filesystem::path>
    collectPlaylistItems (const WallpaperEngine::Data::JSON::JSON& playlistJson, const std::string& name) const;
    std::optional<PlaylistDefinition> buildPlaylistDefinition (
	const WallpaperEngine::Data::JSON::JSON& playlistJson, const std::string& fallbackName
    ) const;
    void registerPlaylist (PlaylistDefinition&& definition);
    [[nodiscard]] const PlaylistDefinition& getPlaylistFromConfig (const std::string& name);

    std::map<std::string, PlaylistDefinition> m_configPlaylists;
    bool m_loadedConfigPlaylists = false;
};
} // namespace WallpaperEngine::Application
