#pragma once

#include <array>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "DynamicValue.h"
#include "Effect.h"
#include "Material.h"
#include "Model.h"
#include "Types.h"
#include "UserSetting.h"
#include "WallpaperEngine/Data/Utils/TypeCaster.h"
#include <memory>

namespace WallpaperEngine::Data::Model {
using namespace WallpaperEngine::Data::Utils;

struct ObjectData {
    int id;
    std::string name;
    std::vector<int> dependencies;
    std::optional<int> parent;
    /** a puppet attachment point of the parent (MDAT): the object rides that bone instead of its origin */
    std::optional<std::string> attachment;
    /** The point of origin of the object */
    UserSettingUniquePtr origin;
    /** Transform fields for generic scene/group objects. Typed objects keep their own transform fields. */
    UserSettingUniquePtr groupScale;
    UserSettingUniquePtr groupAngles;
    UserSettingUniquePtr groupVisible;
    /** parallaxDepth as written on any object (groups too): --parallax-rest spreads root origins by it */
    UserSettingUniquePtr baseParallaxDepth;
    /** the layer's scene.json entry as text, for thisScene.getInitialLayerConfig () */
    std::string initialConfig = {};
};

/**
 * Base class for all objects, represents a single object in the scene
 *
 * @see Image
 * @see Sound
 * @see Particle
 * @see Text
 * @see Light
 */
class Object : public TypeCaster, public ObjectData {
public:
    explicit Object (ObjectData data) noexcept : TypeCaster (), ObjectData (std::move (data)) { };
    ~Object () override = default;
};

/**
 * Overrides effect's passes configuration
 *
 * @see ImageEffect
 * @see EffectPass
 */
struct ImageEffectPassOverride {
    int id;
    ComboMap combos;
    ShaderConstantMap constants;
    TextureMap textures;
    TextureMap usertextures;
    std::optional<std::string> shaderOverride; // Overrides MaterialPass::shader when set
};

/**
 * Override information for an specific effect
 *
 * @see ImageEffect
 * @see Effect
 * @see EffectPass
 * @see ImageEffectPass
 */
struct ImageEffect {
    /** Not sure what it's used for */
    int id;
    /** Effect's name for the editor */
    std::string name;
    /** If this effect is visible or not */
    UserSettingUniquePtr visible;
    /** Pass overrides to apply to the effect's passes */
    std::vector<ImageEffectPassOverrideUniquePtr> passOverrides;
    /** The effect definition */
    EffectUniquePtr effect;
};

/**
 * Animation layers for the puppet warp
 */
struct ImageAnimationLayer {
    int id;
    /** what thisLayer.getAnimationLayer (name) looks up */
    std::string name;
    UserSettingUniquePtr rate;
    UserSettingUniquePtr visible;
    UserSettingUniquePtr blend;
    UserSettingUniquePtr animation;
    /** Adds its change from its first frame on top of the layers before it */
    UserSettingUniquePtr additive;
};

struct ImageData {
    /** The scale of the image */
    UserSettingUniquePtr scale;
    /** The rotation of the image */
    UserSettingUniquePtr angles;
    /** If the image is visible or not */
    UserSettingUniquePtr visible;
    /** The alpha of the image */
    UserSettingUniquePtr alpha;
    /** The color of the image */
    UserSettingUniquePtr color;
    // TODO: WRITE A COUPLE OF ENUMS FOR THIS
    /** The alignment of the image */
    std::string alignment;
    /** The size of the image in pixels */
    glm::vec2 size;
    /** "size" is written in the scene file (an explicit 0 0 is not the same as no size) */
    bool sizeGiven = false;
    /** Parallax depth used for parallax scrolling */
    UserSettingUniquePtr parallaxDepth;
    /** The color blending mode for this image */
    UserSettingUniquePtr colorBlendMode;
    /** The brightness of the image */
    UserSettingUniquePtr brightness;
    /** The material in use for this image */
    ModelUniquePtr model;
    /** The effects applied to this image after the material is rendered */
    std::vector<ImageEffectUniquePtr> effects;
    /** The animation layers used in the puppet warp */
    std::vector<ImageAnimationLayerUniquePtr> animationLayers;
    /** a "shape": "quad" object (no image), drawn as a solid layer running its effects */
    bool shapeQuad = false;
    /** a passthrough (compose) layer copies the scene under it first; false starts from transparent black */
    bool copyBackground = true;
    /** TextData::effectLayer: the text object it belongs to owns the scripts and the placement */
    bool textLayer = false;
    /** orthographic scenes: seen by the perspective camera ("perspectiveoverridefov") instead of the flat one */
    bool perspective = false;
    /** effects reading past the layer's edge get its edge colour, whatever the texture's own flags say */
    bool clampUVs = false;
};

class Image : public Object, public ImageData {
public:
    explicit Image (ObjectData data, ImageData imageData) noexcept :
	Object (std::move (data)), ImageData (std::move (imageData)) { };
    ~Image () override = default;
};

struct SoundData {
    /** Playback mode, loop, */
    // TODO: WRITE AN ENUM FOR THIS
    std::optional<std::string> playbackmode;
    std::vector<std::string> sounds;
    /** waits for a script's play () */
    bool startSilent = false;
};

/**
 * A standalone 3D model object: scene.json "model": "models/x/x.mdl" (not an image's puppet). The .mdl
 * names its own material in its header; CModel reads both when it sets up
 */
struct MeshObjectData {
    std::string model;
    bool castshadow = true;
    /** orthographic scenes: seen by the perspective camera ("perspectiveoverridefov") instead of the flat one */
    bool perspective = false;
    /** what poses a skinned model */
    std::vector<ImageAnimationLayerUniquePtr> animationLayers = {};
};

class MeshObject : public Object, public MeshObjectData {
public:
    explicit MeshObject (ObjectData data, MeshObjectData meshData) noexcept :
	Object (std::move (data)), MeshObjectData (std::move (meshData)) { };
    ~MeshObject () override = default;
};

class Sound : public Object, public SoundData {
public:
    explicit Sound (ObjectData data, SoundData soundData) noexcept :
	Object (std::move (data)), SoundData (std::move (soundData)) { };
    ~Sound () override = default;
};

/**
 * Particle control points for forces and positions
 */
struct ParticleControlPoint {
    int id;
    uint32_t flags;
    glm::vec3 offset;
    bool lockToPointer;
};

/**
 * Particle emitter configuration
 */
struct ParticleEmitter {
    int id;
    std::string name;
    glm::vec3 directions;
    glm::vec3 distanceMin;
    glm::vec3 distanceMax;
    glm::vec3 origin;
    glm::ivec3 sign;
    uint32_t instantaneous;
    float speedMin;
    float speedMax;
    float rate;
    int controlPoint;
    uint32_t flags;
    float cone;
    float delay;
    float duration;
    glm::vec2 audioProcessingBounds;
    int audioProcessingExponent;
    int audioProcessingFrequencyStart;
    int audioProcessingFrequencyEnd;
    int audioProcessingMode;
    float minPeriodicDelay;
    float maxPeriodicDelay;
    float minPeriodicDuration;
    float maxPeriodicDuration;
    uint32_t maxToEmitPerPeriod; // 0 = no limit
};

/**
 * Particle initializer base and implementations
 */
class ParticleInitializerBase : public TypeCaster {
public:
    virtual ~ParticleInitializerBase () = default;
};

class ColorRandomInitializer : public ParticleInitializerBase {
public:
    ColorRandomInitializer (UserSettingUniquePtr min, UserSettingUniquePtr max) :
	min (std::move (min)), max (std::move (max)) { }
    UserSettingUniquePtr min;
    UserSettingUniquePtr max;
};

class HSVColorRandomInitializer : public ParticleInitializerBase {
public:
    HSVColorRandomInitializer (
	UserSettingUniquePtr hueMin, UserSettingUniquePtr hueMax, UserSettingUniquePtr hueSteps,
	UserSettingUniquePtr saturationMin, UserSettingUniquePtr saturationMax, UserSettingUniquePtr valueMin,
	UserSettingUniquePtr valueMax
    ) :
	hueMin (std::move (hueMin)), hueMax (std::move (hueMax)), hueSteps (std::move (hueSteps)),
	saturationMin (std::move (saturationMin)), saturationMax (std::move (saturationMax)),
	valueMin (std::move (valueMin)), valueMax (std::move (valueMax)) { }
    UserSettingUniquePtr hueMin;
    UserSettingUniquePtr hueMax;
    UserSettingUniquePtr hueSteps;
    UserSettingUniquePtr saturationMin;
    UserSettingUniquePtr saturationMax;
    UserSettingUniquePtr valueMin;
    UserSettingUniquePtr valueMax;
};

class SizeRandomInitializer : public ParticleInitializerBase {
public:
    SizeRandomInitializer (UserSettingUniquePtr min, UserSettingUniquePtr max, UserSettingUniquePtr exponent) :
	min (std::move (min)), max (std::move (max)), exponent (std::move (exponent)) { }
    UserSettingUniquePtr min;
    UserSettingUniquePtr max;
    UserSettingUniquePtr exponent;
};

class AlphaRandomInitializer : public ParticleInitializerBase {
public:
    AlphaRandomInitializer (UserSettingUniquePtr min, UserSettingUniquePtr max) :
	min (std::move (min)), max (std::move (max)) { }
    UserSettingUniquePtr min;
    UserSettingUniquePtr max;
};

class LifetimeRandomInitializer : public ParticleInitializerBase {
public:
    LifetimeRandomInitializer (UserSettingUniquePtr min, UserSettingUniquePtr max) :
	min (std::move (min)), max (std::move (max)) { }
    UserSettingUniquePtr min;
    UserSettingUniquePtr max;
};

class VelocityRandomInitializer : public ParticleInitializerBase {
public:
    VelocityRandomInitializer (UserSettingUniquePtr min, UserSettingUniquePtr max) :
	min (std::move (min)), max (std::move (max)) { }
    UserSettingUniquePtr min;
    UserSettingUniquePtr max;
};

class RotationRandomInitializer : public ParticleInitializerBase {
public:
    RotationRandomInitializer (UserSettingUniquePtr min, UserSettingUniquePtr max) :
	min (std::move (min)), max (std::move (max)) { }
    UserSettingUniquePtr min;
    UserSettingUniquePtr max;
};

class AngularVelocityRandomInitializer : public ParticleInitializerBase {
public:
    AngularVelocityRandomInitializer (
	UserSettingUniquePtr min, UserSettingUniquePtr max, UserSettingUniquePtr exponent
    ) : min (std::move (min)), max (std::move (max)), exponent (std::move (exponent)) { }
    UserSettingUniquePtr min;
    UserSettingUniquePtr max;
    UserSettingUniquePtr exponent;
};

class TurbulentVelocityRandomInitializer : public ParticleInitializerBase {
public:
    TurbulentVelocityRandomInitializer (
	UserSettingUniquePtr speedMin, UserSettingUniquePtr speedMax, UserSettingUniquePtr scale,
	UserSettingUniquePtr offset, UserSettingUniquePtr forward, UserSettingUniquePtr timeScale,
	UserSettingUniquePtr phaseMin, UserSettingUniquePtr phaseMax, UserSettingUniquePtr right
    ) :
	speedMin (std::move (speedMin)), speedMax (std::move (speedMax)), scale (std::move (scale)),
	offset (std::move (offset)), forward (std::move (forward)), timeScale (std::move (timeScale)),
	phaseMin (std::move (phaseMin)), phaseMax (std::move (phaseMax)), right (std::move (right)) { }
    UserSettingUniquePtr speedMin;
    UserSettingUniquePtr speedMax;
    UserSettingUniquePtr scale;
    UserSettingUniquePtr offset;
    UserSettingUniquePtr forward;
    UserSettingUniquePtr timeScale;
    UserSettingUniquePtr phaseMin;
    UserSettingUniquePtr phaseMax;
    UserSettingUniquePtr right;
};

class MapSequenceAroundControlPointInitializer : public ParticleInitializerBase {
public:
    MapSequenceAroundControlPointInitializer (
	UserSettingUniquePtr controlPoint, UserSettingUniquePtr count, UserSettingUniquePtr speedMin,
	UserSettingUniquePtr speedMax, glm::vec3 axis, glm::vec2 bounds, bool mirror, uint32_t flags
    ) :
	controlPoint (std::move (controlPoint)), count (std::move (count)), speedMin (std::move (speedMin)),
	speedMax (std::move (speedMax)), axis (axis), bounds (bounds), mirror (mirror),
	flags (flags) { }
    UserSettingUniquePtr controlPoint;
    UserSettingUniquePtr count;
    UserSettingUniquePtr speedMin; // x along the ring, y outwards, z along the axis
    UserSettingUniquePtr speedMax;
    glm::vec3 axis;
    glm::vec2 bounds; // the part of the full turn the sequence covers
    bool mirror;
    uint32_t flags; // 2 = starts over with each emission period
};

class MapSequenceBetweenControlPointsInitializer : public ParticleInitializerBase {
public:
    MapSequenceBetweenControlPointsInitializer (
	float count, glm::vec2 bounds, bool mirror, int controlPointStart, int controlPointEnd, uint32_t flags,
	float arcAmount, glm::vec3 arcDirection, float sizeReductionAmount
    ) :
	count (count), bounds (bounds), mirror (mirror), controlPointStart (controlPointStart),
	controlPointEnd (controlPointEnd), flags (flags), arcAmount (arcAmount), arcDirection (arcDirection),
	sizeReductionAmount (sizeReductionAmount) { }
    float count;
    glm::vec2 bounds;
    bool mirror;
    int controlPointStart;
    int controlPointEnd;
    uint32_t flags; // thinner toward both ends: 1 = position spread, 2 = velocity, 4 = size; 8 = arc; 0x20 = starts over with each emission period
    float arcAmount;
    glm::vec3 arcDirection;
    float sizeReductionAmount;
};

using ParticleInitializerUniquePtr = std::unique_ptr<ParticleInitializerBase>;

/**
 * Particle operator base and implementations
 */
class ParticleOperatorBase : public TypeCaster {
public:
    virtual ~ParticleOperatorBase () = default;
};

class MovementOperator : public ParticleOperatorBase {
public:
    MovementOperator (UserSettingUniquePtr drag, UserSettingUniquePtr gravity) :
	drag (std::move (drag)), gravity (std::move (gravity)) { }
    UserSettingUniquePtr drag;
    UserSettingUniquePtr gravity;
};

class AngularMovementOperator : public ParticleOperatorBase {
public:
    AngularMovementOperator (UserSettingUniquePtr drag, UserSettingUniquePtr force) :
	drag (std::move (drag)), force (std::move (force)) { }
    UserSettingUniquePtr drag;
    UserSettingUniquePtr force;
};

class AlphaFadeOperator : public ParticleOperatorBase {
public:
    AlphaFadeOperator (UserSettingUniquePtr fadeInTime, UserSettingUniquePtr fadeOutTime) :
	fadeInTime (std::move (fadeInTime)), fadeOutTime (std::move (fadeOutTime)) { }
    UserSettingUniquePtr fadeInTime;
    UserSettingUniquePtr fadeOutTime;
};

class SizeChangeOperator : public ParticleOperatorBase {
public:
    SizeChangeOperator (
	UserSettingUniquePtr startTime, UserSettingUniquePtr endTime, UserSettingUniquePtr startValue,
	UserSettingUniquePtr endValue
    ) :
	startTime (std::move (startTime)), endTime (std::move (endTime)), startValue (std::move (startValue)),
	endValue (std::move (endValue)) { }
    UserSettingUniquePtr startTime;
    UserSettingUniquePtr endTime;
    UserSettingUniquePtr startValue;
    UserSettingUniquePtr endValue;
};

class AlphaChangeOperator : public ParticleOperatorBase {
public:
    AlphaChangeOperator (
	UserSettingUniquePtr startTime, UserSettingUniquePtr endTime, UserSettingUniquePtr startValue,
	UserSettingUniquePtr endValue
    ) :
	startTime (std::move (startTime)), endTime (std::move (endTime)), startValue (std::move (startValue)),
	endValue (std::move (endValue)) { }
    UserSettingUniquePtr startTime;
    UserSettingUniquePtr endTime;
    UserSettingUniquePtr startValue;
    UserSettingUniquePtr endValue;
};

class ColorChangeOperator : public ParticleOperatorBase {
public:
    ColorChangeOperator (
	UserSettingUniquePtr startTime, UserSettingUniquePtr endTime, UserSettingUniquePtr startValue,
	UserSettingUniquePtr endValue
    ) :
	startTime (std::move (startTime)), endTime (std::move (endTime)), startValue (std::move (startValue)),
	endValue (std::move (endValue)) { }
    UserSettingUniquePtr startTime;
    UserSettingUniquePtr endTime;
    UserSettingUniquePtr startValue;
    UserSettingUniquePtr endValue;
};

class TurbulenceOperator : public ParticleOperatorBase {
public:
    TurbulenceOperator (
	UserSettingUniquePtr scale, UserSettingUniquePtr speedMin, UserSettingUniquePtr speedMax,
	UserSettingUniquePtr timeScale, UserSettingUniquePtr mask, UserSettingUniquePtr phaseMin,
	UserSettingUniquePtr phaseMax, UserSettingUniquePtr audioProcessingMode,
	UserSettingUniquePtr audioProcessingBounds, UserSettingUniquePtr audioProcessingExponent,
	UserSettingUniquePtr audioProcessingFrequencyStart, UserSettingUniquePtr audioProcessingFrequencyEnd
    ) :
	scale (std::move (scale)), speedMin (std::move (speedMin)), speedMax (std::move (speedMax)),
	timeScale (std::move (timeScale)), mask (std::move (mask)), phaseMin (std::move (phaseMin)),
	phaseMax (std::move (phaseMax)), audioProcessingMode (std::move (audioProcessingMode)),
	audioProcessingBounds (std::move (audioProcessingBounds)),
	audioProcessingExponent (std::move (audioProcessingExponent)),
	audioProcessingFrequencyStart (std::move (audioProcessingFrequencyStart)),
	audioProcessingFrequencyEnd (std::move (audioProcessingFrequencyEnd)) { }
    UserSettingUniquePtr scale;
    UserSettingUniquePtr speedMin;
    UserSettingUniquePtr speedMax;
    UserSettingUniquePtr timeScale;
    UserSettingUniquePtr mask;
    UserSettingUniquePtr phaseMin;
    UserSettingUniquePtr phaseMax;
    UserSettingUniquePtr audioProcessingMode;
    UserSettingUniquePtr audioProcessingBounds;
    UserSettingUniquePtr audioProcessingExponent;
    UserSettingUniquePtr audioProcessingFrequencyStart;
    UserSettingUniquePtr audioProcessingFrequencyEnd;
};

class VortexOperator : public ParticleOperatorBase {
public:
    VortexOperator (
	int controlPoint, int flags, UserSettingUniquePtr axis, UserSettingUniquePtr offset,
	UserSettingUniquePtr distanceInner, UserSettingUniquePtr distanceOuter, UserSettingUniquePtr speedInner,
	UserSettingUniquePtr speedOuter, UserSettingUniquePtr centerForce, UserSettingUniquePtr ringRadius,
	UserSettingUniquePtr ringWidth, UserSettingUniquePtr ringPullDistance, UserSettingUniquePtr ringPullForce,
	UserSettingUniquePtr audioProcessingMode, UserSettingUniquePtr audioProcessingBounds
    ) :
	controlPoint (controlPoint), flags (flags), axis (std::move (axis)), offset (std::move (offset)),
	distanceInner (std::move (distanceInner)), distanceOuter (std::move (distanceOuter)),
	speedInner (std::move (speedInner)), speedOuter (std::move (speedOuter)), centerForce (std::move (centerForce)),
	ringRadius (std::move (ringRadius)), ringWidth (std::move (ringWidth)),
	ringPullDistance (std::move (ringPullDistance)), ringPullForce (std::move (ringPullForce)),
	audioProcessingMode (std::move (audioProcessingMode)),
	audioProcessingBounds (std::move (audioProcessingBounds)) { }
    int controlPoint;
    int flags; // 1 = infinite axis, 2 = maintain distance to center, 4 = ring shape
    UserSettingUniquePtr axis;
    UserSettingUniquePtr offset;
    UserSettingUniquePtr distanceInner; // Standard vortex inner radius
    UserSettingUniquePtr distanceOuter; // Standard vortex outer radius
    UserSettingUniquePtr speedInner;
    UserSettingUniquePtr speedOuter;
    UserSettingUniquePtr centerForce; // Strength to pull particles toward center
    UserSettingUniquePtr ringRadius; // Ring mode: radius of the ring
    UserSettingUniquePtr ringWidth; // Ring mode: width of the ring
    UserSettingUniquePtr ringPullDistance; // Ring mode: distance at which ring attracts particles
    UserSettingUniquePtr ringPullForce; // Ring mode: strength of ring attraction
    UserSettingUniquePtr audioProcessingMode;
    UserSettingUniquePtr audioProcessingBounds;
};

class ControlPointAttractOperator : public ParticleOperatorBase {
public:
    ControlPointAttractOperator (
	int controlPoint, UserSettingUniquePtr origin, UserSettingUniquePtr scale, UserSettingUniquePtr threshold
    ) :
	controlPoint (controlPoint), origin (std::move (origin)), scale (std::move (scale)),
	threshold (std::move (threshold)) { }
    int controlPoint;
    UserSettingUniquePtr origin;
    UserSettingUniquePtr scale;
    UserSettingUniquePtr threshold;
};

class OscillateAlphaOperator : public ParticleOperatorBase {
public:
    OscillateAlphaOperator (
	UserSettingUniquePtr frequencyMin, UserSettingUniquePtr frequencyMax, UserSettingUniquePtr scaleMin,
	UserSettingUniquePtr scaleMax, UserSettingUniquePtr phaseMin, UserSettingUniquePtr phaseMax
    ) :
	frequencyMin (std::move (frequencyMin)), frequencyMax (std::move (frequencyMax)),
	scaleMin (std::move (scaleMin)), scaleMax (std::move (scaleMax)), phaseMin (std::move (phaseMin)),
	phaseMax (std::move (phaseMax)) { }
    UserSettingUniquePtr frequencyMin;
    UserSettingUniquePtr frequencyMax;
    UserSettingUniquePtr scaleMin;
    UserSettingUniquePtr scaleMax;
    UserSettingUniquePtr phaseMin;
    UserSettingUniquePtr phaseMax;
};

class OscillateSizeOperator : public ParticleOperatorBase {
public:
    OscillateSizeOperator (
	UserSettingUniquePtr frequencyMin, UserSettingUniquePtr frequencyMax, UserSettingUniquePtr scaleMin,
	UserSettingUniquePtr scaleMax, UserSettingUniquePtr phaseMin, UserSettingUniquePtr phaseMax
    ) :
	frequencyMin (std::move (frequencyMin)), frequencyMax (std::move (frequencyMax)),
	scaleMin (std::move (scaleMin)), scaleMax (std::move (scaleMax)), phaseMin (std::move (phaseMin)),
	phaseMax (std::move (phaseMax)) { }
    UserSettingUniquePtr frequencyMin;
    UserSettingUniquePtr frequencyMax;
    UserSettingUniquePtr scaleMin;
    UserSettingUniquePtr scaleMax;
    UserSettingUniquePtr phaseMin;
    UserSettingUniquePtr phaseMax;
};

class OscillatePositionOperator : public ParticleOperatorBase {
public:
    OscillatePositionOperator (
	UserSettingUniquePtr frequencyMin, UserSettingUniquePtr frequencyMax, UserSettingUniquePtr scaleMin,
	UserSettingUniquePtr scaleMax, UserSettingUniquePtr phaseMin, UserSettingUniquePtr phaseMax,
	UserSettingUniquePtr mask
    ) :
	frequencyMin (std::move (frequencyMin)), frequencyMax (std::move (frequencyMax)),
	scaleMin (std::move (scaleMin)), scaleMax (std::move (scaleMax)), phaseMin (std::move (phaseMin)),
	phaseMax (std::move (phaseMax)), mask (std::move (mask)) { }
    UserSettingUniquePtr frequencyMin;
    UserSettingUniquePtr frequencyMax;
    UserSettingUniquePtr scaleMin;
    UserSettingUniquePtr scaleMax;
    UserSettingUniquePtr phaseMin;
    UserSettingUniquePtr phaseMax;
    UserSettingUniquePtr mask;
};

using ParticleOperatorUniquePtr = std::unique_ptr<ParticleOperatorBase>;

/**
 * Particle renderer configuration
 */
struct ParticleRenderer {
    enum class Orientation {
	Screen = 0,
	Upright = 1,
	Fixed = 2,
    };

    std::string name;
    float length;
    float maxLength;
    float minLength;
    float subdivision;
    float segments; // ropetrail: number of history segments per particle
    float uvScale;
    bool uvScrolling;
    bool uvSmoothing; // rope only: reduces flickering when lifetimes are identical
    bool fadeAlpha; // ropetrail: fade alpha along trail
    bool fadeSize; // ropetrail: fade size along trail
    // WE 2.9.23 FUN_1401d6370 / FUN_140202920: orientation mode, normalized axis + orthogonal axisUp, flags (bit 0 = ignore object rotation/scale for world basis)
    Orientation orientation = Orientation::Screen;
    glm::vec3 axis = { 0.0f, 1.0f, 0.0f };
    glm::vec3 axisUp = { 0.0f, 0.0f, -1.0f };
    uint32_t flags = 0;
};

/**
 * Child particle system
 */
class Particle;

struct ParticleChild {
    std::string type;
    std::string name;
    int maxCount;
    int controlPointStartIndex;
    uint32_t flags; // 2 = starts over with each emission period of the parent
    float probability;
    glm::vec3 angles;
    glm::vec3 origin;
    glm::vec3 scale;
    std::string particleFile;
    /** the child's own particle system (eventfollow and static children; see ObjectParser::parseParticle) */
    std::shared_ptr<const Particle> data;
};

/**
 * Instance override values
 */
struct ParticleInstanceOverride {
    UserSettingUniquePtr enabled;
    UserSettingUniquePtr alpha;
    UserSettingUniquePtr size;
    UserSettingUniquePtr lifetime;
    UserSettingUniquePtr rate;
    UserSettingUniquePtr speed;
    UserSettingUniquePtr count;
    /** Multiplies the spawn colour, in an HDR scene only (see CParticle::spawnColor) */
    UserSettingUniquePtr brightness;
    UserSettingUniquePtr color; // Replaces particle color
    /** WE's override colour. With a colour initializer in the preset it hue/saturation/value-shifts that
     * initializer (see CParticle::createColorRandomInitializer); without one it tints the particles */
    UserSettingUniquePtr colorn;
    /** "colorn" is present in the scene's instanceoverride (WE's "override colour" flag) */
    bool colornSet = false;
    /** "controlpoint0".."controlpoint7": replaces the preset's control point offset; null when not set */
    std::array<UserSettingUniquePtr, 8> controlPoints = {};

    /** callback (name in the scene's instanceoverride, setting) for every value that is set */
    template <typename F> void forEach (F&& callback) const {
	const std::pair<const char*, const UserSettingUniquePtr*> settings[]
	    = { { "enabled", &enabled }, { "alpha", &alpha }, { "size", &size },   { "lifetime", &lifetime }, { "rate", &rate },
		{ "speed", &speed },     { "count", &count }, { "color", &color }, { "colorn", &colorn },
		{ "brightness", &brightness } };
	for (const auto& [name, setting] : settings) {
	    if (*setting) {
		callback (std::string (name), *setting);
	    }
	}
	for (size_t i = 0; i < controlPoints.size (); i++) {
	    if (controlPoints[i]) {
		callback ("controlpoint" + std::to_string (i), controlPoints[i]);
	    }
	}
    }
};

struct ParticleData {
    /** Position and transformation */
    UserSettingUniquePtr scale;
    UserSettingUniquePtr angles;
    UserSettingUniquePtr visible;

    /** Parallax depth */
    UserSettingUniquePtr parallaxDepth;

    /** Reference to particle definition file */
    std::string particleFile;

    /** Particle system configuration */
    std::string animationMode;
    float sequenceMultiplier;
    uint32_t maxCount;
    /** seconds the system is simulated before its first frame (WE "starttime": pre-warm) */
    float startTime;
    uint32_t flags;

    /** Material for rendering */
    ModelUniquePtr material;

    /** Emitters, initializers, operators, renderers */
    std::vector<ParticleEmitter> emitters;
    std::vector<ParticleInitializerUniquePtr> initializers;
    std::vector<ParticleOperatorUniquePtr> operators;
    std::vector<ParticleRenderer> renderers;
    std::vector<ParticleControlPoint> controlPoints;
    std::vector<ParticleChild> children;

    /** Instance override */
    ParticleInstanceOverride instanceOverride;
};

class Particle : public Object, public ParticleData {
public:
    explicit Particle (ObjectData data, ParticleData particleData) noexcept :
	Object (std::move (data)), ParticleData (std::move (particleData)) { };
    ~Particle () override = default;
};

/**
 * Text object data. Phase 1 of text support covers only static text;
 * dynamic (script-driven) text captures the script source for a future
 * pass but renders whatever initial value the scene provides.
 */
struct TextData {
    /** Initial text content to render (for scripted text, this is the `value` placeholder) */
    UserSettingUniquePtr text;
    /** Font reference from scene (e.g. "fonts/VCR_OSD_MONO.ttf" or "systemfont_arial") */
    std::string font;
    /** Font size in points, optionally bound to a user setting or script */
    UserSettingUniquePtr pointSize;
    /** Bounding box size */
    glm::vec2 size;
    /** Scale (x, y, z) */
    UserSettingUniquePtr scale;
    /** Text color as linear-space RGB */
    UserSettingUniquePtr color;
    /** Alpha multiplier */
    UserSettingUniquePtr alpha;
    /** Colour multiplier, counts in an HDR scene only (as on images) */
    UserSettingUniquePtr brightness;
    /** Whether the text is visible */
    UserSettingUniquePtr visible;
    /** Horizontal alignment: "left", "center", "right" */
    std::string alignment;
    /** Vertical alignment: "top", "center", "bottom" */
    std::string verticalalign;
    /** Screen edge or corner the text keeps its distance to when the scene is cropped ("left", "topright"…, "none") */
    std::string anchor;
    /** Padding inside the bounding box (x, y). WE writes this either as a "x y" string or as a
     *  bare scalar meaning both axes; JsonExtensions::get<vec> accepts both forms. */
    glm::vec2 padding;
    /** Extra texels after each glyph (x) and between lines (y) */
    glm::vec2 spacing;
    /** limitwidth / maxwidth: wraps lines longer than this many texels */
    bool limitWidth;
    UserSettingUniquePtr maxWidth;
    /** limitrows / maxrows: draws at most this many lines, limituseellipsis ends a cut text with "…" */
    bool limitRows;
    int maxRows;
    bool ellipsis;
    /** Text blur, outline and drop-shadow styling (rendered in CText::rebuildTextureFrom) */
    UserSettingUniquePtr blur;
    UserSettingUniquePtr blurSize;
    UserSettingUniquePtr outline;
    UserSettingUniquePtr outlineColor;
    UserSettingUniquePtr outlineThickness;
    UserSettingUniquePtr dropShadow;
    UserSettingUniquePtr dropShadowColor;
    UserSettingUniquePtr dropShadowOffset;
    UserSettingUniquePtr dropShadowOpacity;
    UserSettingUniquePtr dropShadowSize;
    /** colorBlendMode, as on images (0 = normal; CText blends against a copy of the framebuffer) */
    UserSettingUniquePtr colorBlendMode;
    /**
     * The effects on the text, held by an image layer that can run them on the drawn text. nullptr = none.
     * CText draws the simple ones itself and runs the others through this layer (see CText::loadEffects)
     */
    std::unique_ptr<Image> effectLayer;
    /** orthographic scenes: seen by the perspective camera ("perspectiveoverridefov") instead of the flat one */
    bool perspective = false;
};

class Text : public Object, public TextData {
public:
    explicit Text (ObjectData data, TextData textData) noexcept :
	Object (std::move (data)), TextData (std::move (textData)) { };
    ~Text () override = default;
};
/**
 * Scene light ("light": point/lpoint, spot/lspot, tube/ltube, directional/ldirectional). Drawn by no pass of
 * its own: its values feed the g_LPoint_* / g_LSpot_* / ... arrays of every lit material each frame
 */
struct LightData {
    /** the type as written, "point" and "lpoint" are the old and the new generation of the same light */
    std::string light;
    UserSettingUniquePtr color;
    UserSettingUniquePtr intensity;
    UserSettingUniquePtr radius;
    UserSettingUniquePtr exponent;
    /** spot cone, degrees */
    UserSettingUniquePtr innercone;
    UserSettingUniquePtr outercone;
    /** tube: the other end, in the light's own space */
    UserSettingUniquePtr controlpoint;
    bool castshadow = false;
    /** directional shadows: how far from the camera each of the three cascades reaches */
    glm::vec3 cascades = { 2.0f, 8.0f, 50.0f };
};

class Light : public Object, public LightData {
public:
    explicit Light (ObjectData data, LightData lightData) noexcept :
	Object (std::move (data)), LightData (std::move (lightData)) { };
    ~Light () override = default;
};

/**
 * One flight of a camera object: where the eye is, what it looks at and its up, a channel per component, played over
 * eye.length frames. fov counts in perspective scenes, zoom in flat ones
 */
struct CameraPath {
    std::string name;
    TimelineAnimation eye;
    TimelineAnimation center;
    TimelineAnimation up;
    TimelineAnimation fov;
    TimelineAnimation zoom;
};

/**
 * Camera object ("camera": "default"): the last visible one in the scene's list is the view. The paths in its "path"
 * file play one after another and move it
 */
struct SceneCameraData {
    UserSettingUniquePtr zoom;
    /** vertical field of view in degrees, perspective scenes only */
    UserSettingUniquePtr fov;
    /** the visible ones */
    std::vector<CameraPath> paths;
    /** "queuemode": the file's order, or shuffled */
    bool sequential = false;
    /** "repeatsequence": start over once every path has played, else stay at the end of the last */
    bool repeatSequence = true;
    /** "disableaftercompletion": without a repeat, hide the camera at the end */
    bool disableAfterCompletion = false;
};

class SceneCamera : public Object, public SceneCameraData {
public:
    explicit SceneCamera (ObjectData data, SceneCameraData cameraData) noexcept :
	Object (std::move (data)), SceneCameraData (std::move (cameraData)) { };
    ~SceneCamera () override = default;
};
} // namespace WallpaperEngine::Data::Model
