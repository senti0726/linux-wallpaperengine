#pragma once

#include "CRenderable.h"
#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Render/Objects/Effects/CPass.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"
#include "WallpaperEngine/Scripting/ScriptableObject.h"

#include <array>
#include <functional>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <memory>
#include <random>
#include <vector>

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Data::Model;

namespace WallpaperEngine::Render::Objects {

constexpr uint32_t DEFAULT_MAX_PARTICLES = 1000;

/**
 * Runtime particle instance state
 */
struct ParticleInstance {
    // Position and movement
    glm::vec3 position { 0.0f };
    glm::vec3 velocity { 0.0f };
    glm::vec3 acceleration { 0.0f };

    // Rotation
    glm::vec3 rotation { 0.0f };
    glm::vec3 angularVelocity { 0.0f };
    glm::vec3 angularAcceleration { 0.0f };

    // Visual properties
    glm::vec3 color { 1.0f };
    float alpha { 1.0f };
    float size { 20.0f };
    float frame { 0.0f }; // Current animation frame

    // Lifetime
    float lifetime { 1.0f }; // Total lifetime in seconds
    float age { 0.0f }; // Current age in seconds

    // Oscillator state (per-particle random values)
    // base is updated by alphafade/sizechange operators so oscillation combines properly
    struct {
	float frequency { 0.0f };
	float scale { 1.0f };
	float phase { 0.0f };
	float base { 1.0f };
	bool initialized { false };
    } oscillateAlpha, oscillateSize;

    struct {
	glm::vec3 frequency { 0.0f };
	glm::vec3 scale { 1.0f };
	glm::vec3 phase { 0.0f };
	bool initialized { false };
    } oscillatePosition;

    // Initial values for resets/multipliers
    struct {
	glm::vec3 color { 1.0f };
	float alpha { 1.0f };
	float size { 20.0f };
	float lifetime { 1.0f };
    } initial;

    bool alive { false };

    // eventfollow children: uid is this particle's spawn number (0 = none); a child particle pins
    // itself to the parent particle whose uid is followUid; followOffset is that parent's position
    // as of the last frame (see CParticle::followParent)
    uint32_t uid { 0 };
    uint32_t followUid { 0 };
    glm::vec3 followOffset { 0.0f };

    // Get normalized lifetime position (0.0 to 1.0)
    float getLifetimePos () const { return lifetime > 0.0f ? (age / lifetime) : 1.0f; }

    bool isAlive () const { return alive && age < lifetime; }

    // ropetrail: this particle's own past positions, newest first (snapshots on the system's
    // shared history clock, see CParticle::updateRopeTrails)
    static constexpr int MAX_TRAIL = 33;
    std::array<glm::vec3, MAX_TRAIL> trail {};
    int trailCount { 0 };
};

/**
 * Control point runtime data
 */
struct ControlPointData {
    glm::vec3 position { 0.0f };
    glm::vec3 offset { 0.0f };
    bool linkMouse { false };
    bool worldSpace { false };
};

/**
 * Particle emitter function
 */
using EmitterFunc = std::function<void (std::vector<ParticleInstance>&, uint32_t&, float)>;

/**
 * Particle initializer function
 */
using InitializerFunc = std::function<void (ParticleInstance&)>;

/**
 * Particle operator function
 */
using OperatorFunc = std::function<
    void (std::vector<ParticleInstance>&, uint32_t, const std::vector<ControlPointData>&, float, float)>;

class CParticle final : public CRenderable, public Scripting::ScriptableObject {
    friend CObject;

public:
    CParticle (Wallpapers::CScene& scene, const Particle& particle);
    ~CParticle ();

    void setup () override;
    void render () override;
    void update (float dt);

    // the script API's IParticleSystem
    void play ();
    void pause () { m_paused = true; }
    void stop ();
    [[nodiscard]] bool isPlaying () const;
    void emitParticles (uint32_t count) { m_pendingEmit += count; }

    [[nodiscard]] const Particle& getParticle () const;

    [[nodiscard]] const float& getAlpha () const override;
    [[nodiscard]] const glm::vec3& getColor () const override;
    [[nodiscard]] const glm::vec4& getColor4 () const override;
    [[nodiscard]] const glm::vec3& getCompositeColor () const override;

protected:
    void setupEmitters ();
    void setupInitializers ();
    void setupOperators ();

    // Emitter creators
    /** an emitter's timers, one set per followed particle in an eventfollow child */
    struct EmitterClock {
	explicit EmitterClock (const ParticleEmitter& emitter) :
	    delay (emitter.delay), duration (emitter.duration), instantaneous (emitter.instantaneous) { }
	float delay;
	float duration;
	uint32_t instantaneous; // a burst still to come
	float pending { 0.0f }; // particles the rate owes, below 0 after a burst
	float period { 0.0f }; // time left in the period, or minus the time left in the pause
	uint32_t emittedInPeriod { 0 };
	bool finished { false };
    };
    /** advances the clock and returns how many particles to spawn this frame */
    uint32_t emissionCount (const ParticleEmitter& emitter, EmitterClock& clock, uint32_t count, float dt);
    void startPeriod ();
    void restartEmitters ();
    /** changes when a mapsequence initializer has to start over */
    [[nodiscard]] uint32_t sequenceRestarts (bool everyPeriod) const {
	return m_restarts + (everyPeriod ? m_periodStarts : 0);
    }
    EmitterFunc createBoxEmitter (const ParticleEmitter& emitter);
    EmitterFunc createSphereEmitter (const ParticleEmitter& emitter);

    // Initializer creators
    InitializerFunc createColorRandomInitializer (const ColorRandomInitializer& init);
    InitializerFunc createHSVColorRandomInitializer (const HSVColorRandomInitializer& init);
    InitializerFunc createSizeRandomInitializer (const SizeRandomInitializer& init);
    InitializerFunc createAlphaRandomInitializer (const AlphaRandomInitializer& init);
    InitializerFunc createLifetimeRandomInitializer (const LifetimeRandomInitializer& init);
    InitializerFunc createVelocityRandomInitializer (const VelocityRandomInitializer& init);
    InitializerFunc createRotationRandomInitializer (const RotationRandomInitializer& init);
    InitializerFunc createAngularVelocityRandomInitializer (const AngularVelocityRandomInitializer& init);
    InitializerFunc createTurbulentVelocityRandomInitializer (const TurbulentVelocityRandomInitializer& init);
    InitializerFunc
    createMapSequenceAroundControlPointInitializer (const MapSequenceAroundControlPointInitializer& init);
    InitializerFunc
    createMapSequenceBetweenControlPointsInitializer (const MapSequenceBetweenControlPointsInitializer& init);

    /** Positions of the control points the cursor doesn't drive, in the system's own y-down space */
    void updateControlPoints ();

    // Operator creators
    OperatorFunc createMovementOperator (const MovementOperator& op);
    OperatorFunc createAngularMovementOperator (const AngularMovementOperator& op);
    OperatorFunc createAlphaFadeOperator (const AlphaFadeOperator& op);
    OperatorFunc createSizeChangeOperator (const SizeChangeOperator& op);
    OperatorFunc createAlphaChangeOperator (const AlphaChangeOperator& op);
    OperatorFunc createColorChangeOperator (const ColorChangeOperator& op);
    OperatorFunc createTurbulenceOperator (const TurbulenceOperator& op);
    OperatorFunc createVortexOperator (const VortexOperator& op);
    OperatorFunc createControlPointAttractOperator (const ControlPointAttractOperator& op);
    OperatorFunc createOscillateAlphaOperator (const OscillateAlphaOperator& op);
    OperatorFunc createOscillateSizeOperator (const OscillateSizeOperator& op);
    OperatorFunc createOscillatePositionOperator (const OscillatePositionOperator& op);

    // Rendering
    void renderSprites ();
    void renderRope ();
    void updateRopeTrails (float dt);
    // "starttime" warm-up: run the system starttime seconds ahead before its first frame
    void warmUp (double endTime);
    void startUp (double time);
    void setupPass ();
    void setupGeometryCallbacks (Effects::CPass& pass, GLuint vao);
    void setupParticleUniforms (
	Effects::CPass& pass, const glm::vec4& renderVar0, const glm::vec3& orientationUp,
	const glm::vec3& orientationRight, const glm::vec3& orientationForward
    );
    void computeOrientationBasis (
	const ParticleRenderer& renderer, const glm::mat4& drawModel, glm::vec3& outUp, glm::vec3& outRight,
	glm::vec3& outForward
    ) const;
    static void bindSpriteAttributes (GLuint program);
    void setupExtraPasses (const MaterialPass& firstPass);
    void updateMatrices ();
    void applyParallaxToModelMatrix ();
    void updateParticleViewProjection ();
    void updateParticleRenderVars ();

    struct ColorOverrideState {
	glm::vec3 reference { 1.0f };
	glm::vec3 target { 1.0f };
	bool hasColor { false };
	bool applied { false };
	bool multiplied { false };
    };
    [[nodiscard]] ColorOverrideState resolveColorOverride () const;
    /** whether the systems above this one let the object's override colour through */
    [[nodiscard]] bool colorOverrideReaches () const;
    /** whether the event children this system spawns get the override colour */
    [[nodiscard]] bool passesColorOverride () const;
    [[nodiscard]] glm::vec3 spawnColor () const;

    // eventfollow / static / eventdeath children
    void setupChildren ();
    void emitFollowing (float dt);
    void resizePool (uint32_t count);
    /** Makes room for a particle at index `count`; false when the pool's cap is reached */
    bool reserveParticle (std::vector<ParticleInstance>& particles, uint32_t count) const;
    void reserveQuads (size_t quads, size_t floatsPerVertex);
    void followParent ();
    void spawnEventDeath (const glm::vec3& deadPosition);
    void resetForRespawn ();
    [[nodiscard]] bool hasActiveEmitters () const;
    [[nodiscard]] bool isEventFinished () const;

private:
    const Particle& m_particle;

    std::vector<ParticleInstance> m_particles;
    uint32_t m_particleCount { 0 };
    uint32_t m_maxParticles { DEFAULT_MAX_PARTICLES };

    std::vector<EmitterFunc> m_emitters;
    std::vector<InitializerFunc> m_initializers;
    std::vector<OperatorFunc> m_operators;

    std::vector<ControlPointData> m_controlPoints;

    std::vector<float> m_vertices;
    std::vector<uint32_t> m_indices;

    double m_time { 0.0 };
    bool m_started { false };
    bool m_warmingUp { false };
    bool m_paused { false }; // a script paused or stopped the emitters, see isPaused ()
    uint32_t m_pendingEmit { 0 }; // emitParticles () calls since the last update
    uint32_t m_forcedEmit { 0 }; // set while those run: each emitter spawns this many, whatever its timers say
    /** a static child pauses with its parent */
    [[nodiscard]] bool isPaused () const { return m_paused || (m_staticParent != nullptr && m_staticParent->isPaused ()); }
    void clearParticles ();
    // Simulation clock: advances by the rate-scaled dt, like WE's per-system time (+0x3f0, FUN_1402308a0).
    // Operators and noise read this, not wall time
    double m_simTime { 0.0 };
    float m_lastStep { 0.0f };

    // CPass-based rendering
    Effects::CPass* m_pass { nullptr };
    std::unique_ptr<ImageEffectPassOverride> m_passOverride;
    std::shared_ptr<FBOProvider> m_passFBOProvider;
    TextureMap m_passBinds;
    // the second and later entries of the system's renderer list, drawn over the first with the same quads
    struct ExtraPass {
	ImageEffectPassOverride passOverride;
	glm::vec4 renderVar0 { 0.0f };
	std::unique_ptr<Effects::CPass> pass;
	GLuint vao { 0 };
	size_t rendererIndex { 0 };
	glm::vec3 orientationUp { 0.0f, -1.0f, 0.0f };
	glm::vec3 orientationRight { 1.0f, 0.0f, 0.0f };
	glm::vec3 orientationForward { 0.0f, 0.0f, 1.0f };
    };
    std::vector<std::unique_ptr<ExtraPass>> m_extraPasses;
    GLsizei m_activeIndexCount { 0 };

    // REFRACT support: copy of scene FBO to avoid read-write conflict
    bool m_hasRefract { false };
    std::shared_ptr<CFBO> m_refractFBO;

    // OpenGL buffers
    GLuint m_vao { 0 };
    GLuint m_vbo { 0 };
    GLuint m_ebo { 0 };
    GLint m_prevVAO { 0 };

    // Particle-specific uniform data (stored here, pointed to by CPass)
    glm::mat4 m_modelMatrix { 1.0f };
    glm::mat4 m_modelMatrixInverse { 1.0f };
    glm::mat4 m_mvpMatrix { 1.0f };
    glm::mat4 m_mvpMatrixInverse { 1.0f };
    // what the pass draws with. Equal to the object matrices above, except for a world-space
    // system (flags & 1): WE draws those with the scene root, so the object transform is applied
    // to positions on the CPU and never reaches sprite/rope sizes (Meteors 3413921910, scale 3.5)
    glm::mat4 m_drawModelMatrix { 1.0f };
    glm::mat4 m_drawModelMatrixInverse { 1.0f };
    glm::mat4 m_drawMvpMatrix { 1.0f };
    glm::mat4 m_drawMvpMatrixInverse { 1.0f };
    bool isWorldSpace () const { return (m_particle.flags & 1) != 0; }
    void updateDrawMatrices ();
    /** the top of the chain of child systems: the one a compose layer's renderInto () was called on */
    [[nodiscard]] const CParticle& drawRoot () const;
    /** the draw itself, into the scene or the compose layer's buffer */
    void drawPass ();
    glm::mat4 m_viewProjectionMatrix { 1.0f };
    glm::vec3 m_orientationUp { 0.0f, -1.0f, 0.0f };
    glm::vec3 m_orientationRight { 1.0f, 0.0f, 0.0f };
    glm::vec3 m_orientationForward { 0.0f, 0.0f, 1.0f };
    glm::vec3 m_viewUp { 0.0f, 1.0f, 0.0f };
    glm::vec3 m_viewRight { 1.0f, 0.0f, 0.0f };
    glm::vec3 m_eyePosition { 0.0f, 0.0f, 1000.0f };
    glm::vec4 m_renderVar0 { 0.0f };
    glm::vec4 m_renderVar1 { 0.0f };

    // Spritesheet animation data
    int m_spritesheetCols { 0 };
    int m_spritesheetRows { 0 };
    int m_spritesheetFrames { 0 };
    float m_spritesheetDuration { 1.0f };
    // a spritesheet's cell size and unpadded atlas size in texels (the GL texture is padded to a
    // power of two around it); see setupSpritesheetGeometry
    glm::vec2 m_spritesheetCell { 0.0f };
    glm::vec2 m_spritesheetAtlas { 0.0f };
    glm::vec2 m_spritesheetTexture { 0.0f };
    void setupSpritesheetGeometry ();

    // Material shader constants
    float m_refractAmount { 0.05f }; // Default from shader annotation

    // Renderer configuration
    bool m_useTrailRenderer { false };
    float m_trailLength { 0.05f };
    float m_trailMaxLength { 10.0f };
    float m_trailMinLength { 0.0f };
    // Rope renderer (rope + ropetrail both use genericropeparticle shader)
    bool m_useRopeRenderer { false };
    int m_ropeSubdivision { 4 }; // Catmull-Rom subdivisions between points (smoothing)
    int m_ropeSegments { 4 }; // ropetrail: historical position snapshots per particle
    bool m_ropeTrail { false }; // ropetrail: one rope per particle through its history
    bool m_ropeFadeAlpha { false };
    bool m_ropeFadeSize { false };
    float m_ropeTrailTimer { 0.0f }; // time since the last history snapshot
    float m_ropeUVScale { 1.0f };
    bool m_ropeUVScrolling { false };
    bool m_ropeUVSmoothing { true }; // rope only
    bool m_uniformLifetimes { false }; // true when lifetime min==max (enables UV smoothing)

    // Per-vertex float counts for different renderer types
    static constexpr int SPRITE_FLOATS_PER_VERTEX = 17;
    static constexpr int ROPE_FLOATS_PER_VERTEX = 26;

    // Transformed origin (screen space to centered space conversion)
    glm::vec3 m_transformedOrigin { 0.0f };

    // Last known resolution for detecting changes

    // Random number generator
    std::mt19937 m_rng;

    bool m_initialized { false };

    struct EventChild {
	std::unique_ptr<CParticle> system;
	const Particle* data { nullptr };
	glm::mat4 baseLocal { 1.0f };
	float probability { 1.0f };
	uint32_t maxCount { DEFAULT_MAX_PARTICLES };
	// "static": its own emitters, placed at the child's origin/angles/scale in the parent's object
	// space, on the parent's clock; not tied to the parent's particles (3460798524's katakana columns)
	bool isStatic { false };
	// "eventdeath": spawns an independent one-shot child system at a dying parent particle's position
	bool isEventDeath { false };
	// child flag 2: starts over with each period of its parent's periodic emitter
	bool restartsWithPeriod { false };
	std::vector<std::unique_ptr<CParticle>> active;
	std::vector<std::unique_ptr<CParticle>> pool;
    };
    std::vector<EventChild> m_children;
    CParticle* m_follow { nullptr }; // set on a child: the system whose particles it follows
    struct Follower {
	uint32_t uid; // the parent particle
	std::vector<EmitterFunc> emitters; // copies of m_emitters, each with its own timers
    };
    std::vector<Follower> m_followers;
    CParticle* m_staticParent { nullptr }; // set on a static child: the system whose object space it lives in
    CParticle* m_eventParent { nullptr }; // set on an eventdeath child: the parent whose particle spawned it
    glm::vec3 m_parentScale { 1.0f }; // scale of the parent chain (not this object's own)
    float m_parentAngle { 0.0f }; // z turn of the parent chain
    void updateObjectTransform (); // m_transformedOrigin and the two above, as they are this frame
    glm::mat4 m_childLocal { 1.0f }; // a static/eventdeath child's transform in parent/world space
    uint32_t m_nextUid { 0 };
    uint32_t m_periodStarts { 0 };
    uint32_t m_restarts { 0 };
};
} // namespace WallpaperEngine::Render::Objects
