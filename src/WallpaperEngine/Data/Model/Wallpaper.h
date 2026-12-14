#pragma once

#include <memory>

#include <glm/glm.hpp>
#include <utility>

#include "Object.h"
#include "Types.h"
#include "WallpaperEngine/Data/Utils/TypeCaster.h"

namespace WallpaperEngine::Data::Model {
using namespace WallpaperEngine::Data::Utils;

struct WallpaperData {
    std::string filename;
    Project& project;
};

class Wallpaper : public TypeCaster, public WallpaperData {
public:
    explicit Wallpaper (WallpaperData data) noexcept : TypeCaster (), WallpaperData (std::move (data)) { };
    ~Wallpaper () override = default;
};

class Video final : public Wallpaper {
public:
    explicit Video (WallpaperData data) noexcept : Wallpaper (std::move (data)) { }

    ~Video () override = default;
};

class Web final : public Wallpaper {
public:
    explicit Web (WallpaperData data) noexcept : Wallpaper (std::move (data)) { }

    ~Web () override = default;
};

struct SceneData {
    struct {
	UserSettingUniquePtr ambient;
	UserSettingUniquePtr skylight;
	UserSettingUniquePtr clear;
	/** only read by scripts: the scene is always cleared */
	UserSettingUniquePtr clearEnabled;
    } colors;
    /** "fogdistance*" and "fogheight*", drawn on the models of a perspective scene */
    struct Fog {
	UserSettingUniquePtr enabled;
	UserSettingUniquePtr color;
	UserSettingUniquePtr start;
	UserSettingUniquePtr end;
	UserSettingUniquePtr startDensity;
	UserSettingUniquePtr endDensity;
    };
    Fog fogDistance;
    Fog fogHeight;
    /**
     * Camera configuration
     */
    struct Camera {
	/** Enable fade effect */
	UserSettingUniquePtr fade;
	/** Used by the software to allow the users to preview the background or not? */
	bool preview;

	/**
	 * Bloom effect configuration
	 */
	struct {
	    /** If bloom is enabled or not */
	    UserSettingUniquePtr enabled;
	    /** Bloom's strength to pass onto the shader */
	    UserSettingUniquePtr strength;
	    /** Bloom's threshold to pass onto the shader */
	    UserSettingUniquePtr threshold;
	    /** "hdr" scenes only: WE's float bloom chain (hdr_downsample/hdr_upsample, combine_hdr) */
	    float hdrScatter = 1.0f;
	    float hdrFeather = 0.1f;
	    int hdrIterations = 8;
	    glm::vec3 tint = glm::vec3 (1.0f);
	} bloom;
	/**
	 * Parallax effect configuration
	 */
	struct {
	    UserSettingUniquePtr enabled;
	    UserSettingUniquePtr amount;
	    UserSettingUniquePtr delay;
	    UserSettingUniquePtr mouseInfluence;
	} parallax;

	/**
	 * Shake effect configuration
	 */
	struct {
	    UserSettingUniquePtr enabled;
	    UserSettingUniquePtr amplitude;
	    UserSettingUniquePtr roughness;
	    UserSettingUniquePtr speed;
	} shake;

	/**
	 * Position configuration
	 */
	struct {
	    glm::vec3 center;
	    glm::vec3 eye;
	    glm::vec3 up;
	} configuration;

	/**
	 * Projection information
	 */
	struct {
	    int width;
	    int height;
	    bool isAuto;
	    UserSettingUniquePtr nearz;
	    UserSettingUniquePtr farz;
	    UserSettingUniquePtr fov;
	    UserSettingUniquePtr perspectiveOverrideFov;
	    /** general.zoom, multiplied with the active camera object's own zoom */
	    UserSettingUniquePtr zoom;
	    /** false: a perspective scene ("orthogonalprojection" null), where WE's zoom does nothing */
	    bool isOrthogonal;
	    /** "orthogonalprojection": null, a real 3D scene (a missing key stays flat and auto-sized) */
	    bool isPerspective;
	    /** "transparentsorting", perspective scenes: see-through layers are drawn last, farthest first */
	    UserSettingUniquePtr transparentSorting;
	} projection;
    } camera;

    ObjectList objects;
    /** the scene's "hdr" flag: float framebuffers, the HDR shader combo and WE's float bloom */
    bool hdr = false;
    /** scene.json's "version" (0 when missing): WE keeps old behaviour for old scenes, see CParticle's colorrandom */
    int version = 0;
};

class Scene final : public Wallpaper, public SceneData {
public:
    explicit Scene (WallpaperData data, SceneData sceneData) noexcept :
	Wallpaper (std::move (data)), SceneData (std::move (sceneData)) { }

    ~Scene () override = default;
};
} // namespace WallpaperEngine::Data::Model
