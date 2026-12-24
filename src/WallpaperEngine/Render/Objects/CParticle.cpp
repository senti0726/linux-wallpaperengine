#include "CParticle.h"

#include "WallpaperEngine/Data/Model/Property.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Maths.h"
#include "WallpaperEngine/Render/Utils/NoiseUtils.h"

#include <GL/glew.h>
#include <algorithm>
#include <cmath>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <iterator>
#include <limits>
#include <map>
#include <random>
#include <tuple>
#include <utility>

extern double g_SceneTime;
extern float g_Frametime;

using namespace WallpaperEngine::Render::Objects;
using namespace WallpaperEngine::Render::Utils;
using namespace WallpaperEngine::Data::Model;

namespace {
// What one step of drag leaves of a velocity. WE weakens drag below 40 fps: FUN_140236cd0 multiplies its time step by
// min (1, 0.025 / frametime) ^ 0.7, so at 30 fps 2978204069's birds settle 22 % faster than at 60.
// WPE_DRAG_FPS=30 gives a render at another rate the drag of WE's 30 fps captures.
float dragFactor (float drag, float dt) {
    static const char* fps = getenv ("WPE_DRAG_FPS");
    const float frametime = fps != nullptr && atof (fps) > 0.0 ? 1.0f / static_cast<float> (atof (fps)) : g_Frametime;
    const float scale = frametime > 0.025f ? std::pow (0.025f / frametime, 0.7f) : 1.0f;
    return std::max (1.0f - drag * dt * scale, 0.0f);
}
}

CParticle::CParticle (Wallpapers::CScene& scene, const Particle& particle) :
    CObject (scene, particle), CRenderable (scene, particle, *particle.material->material),
    ScriptableObject (scene, particle), m_particle (particle) {
    this->registerProperty ("scale", *particle.scale->value);
    this->registerProperty ("angles", *particle.angles->value);
    this->registerProperty ("visible", *particle.visible->value);
    this->registerProperty ("parallaxDepth", *particle.parallaxDepth->value);
    // scripts on the instanceoverride: 3151551777's day birds have a `count` script that returns 0 at night. A child
    // system's copy has no script of its own, it follows its parent's values (ObjectParser::parseParticle)
    particle.instanceOverride.forEach ([this] (const std::string& name, const UserSettingUniquePtr& setting) {
	if (setting->value->getScriptSource ().has_value ()) {
	    this->registerProperty ("instanceoverride." + name, *setting->value);
	}
    });

    this->detectTexture ();
    // Random seed per run, as WE does. WPE_SEED=N makes a render repeatable (A/B tests): each system gets
    // N + its object id + how many systems with that id came before it (children share the parent's id),
    // so hiding one object leaves the others' numbers alone.
    if (const char* seed = getenv ("WPE_SEED"); seed != nullptr && *seed != '\0') {
	static std::map<int, uint32_t> created;
	const int id = particle.id;
	std::seed_seq seq { static_cast<uint32_t> (strtoul (seed, nullptr, 10)), static_cast<uint32_t> (id), created[id]++ };
	m_rng.seed (seq);
    } else {
	std::random_device rd;
	m_rng.seed (rd ());
    }

    // Read renderer configuration early to determine rendering mode
    if (!m_particle.renderers.empty ()) {
	const auto& renderer = m_particle.renderers[0];
	if (renderer.name == "rope" || renderer.name == "ropetrail") {
	    // Both rope and ropetrail use genericropeparticle shader
	    m_useRopeRenderer = true;
	    m_ropeSubdivision = std::max (0, static_cast<int> (renderer.subdivision));
	    m_ropeUVScale = renderer.uvScale;
	    m_ropeUVScrolling = renderer.uvScrolling;
	    m_ropeUVSmoothing = renderer.uvSmoothing;

	    if (renderer.name == "ropetrail") {
		// Each particle drags its own rope through its past positions. This used to set
		// m_useTrailRenderer and so drew ONE rope through all particles in spawn order, like
		// "rope": 3413921910's shooting stars became a web of lines across the sky. WE's
		// TRAILRENDERER branch of genericropeparticle needs a history clock in g_RenderVar0 we
		// don't reproduce, so the trail goes through the plain rope path, chain by chain.
		m_ropeTrail = true;
		m_trailLength = renderer.length;
		m_ropeSegments = std::clamp (static_cast<int> (renderer.segments), 1, ParticleInstance::MAX_TRAIL - 1);
		m_ropeFadeAlpha = renderer.fadeAlpha;
		m_ropeFadeSize = renderer.fadeSize;
	    }
	} else if (renderer.name == "spritetrail") {
	    // spritetrail uses genericparticle with TRAILRENDERER combo
	    m_useTrailRenderer = true;
	    m_trailLength = renderer.length;
	    m_trailMaxLength = renderer.maxLength;
	    m_trailMinLength = renderer.minLength;
	}
    }

    // The pool is the preset's maxcount as-is. WE's instanceoverride "count" does not resize it: the
    // particle parser binds count only to emitter "rate" and "maxtoemitperperiod" (and a couple of
    // operator values), never to maxcount (decompile, wallpaper/PROGRESS.md session 15)
    m_maxParticles = (particle.maxCount > 0) ? particle.maxCount : DEFAULT_MAX_PARTICLES;

    resizePool (m_maxParticles);
}

void CParticle::resizePool (uint32_t count) {
    // only the cap: the pool and the vertex buffers grow with what is alive. A scene may ask for far more than
    // it ever spawns (3329696602's shooting stars: maxcount 100000, 16 trail segments x 16 subdivisions, 11 GB)
    m_maxParticles = count;
    m_particles.resize (std::min (m_maxParticles, 256u));
}

bool CParticle::reserveParticle (std::vector<ParticleInstance>& particles, uint32_t count) const {
    if (count >= m_maxParticles) {
	return false;
    }
    if (count >= particles.size ()) {
	particles.resize (std::min<size_t> (m_maxParticles, std::max<size_t> (count + 1, particles.size () * 2)));
    }
    return true;
}

void CParticle::reserveQuads (size_t quads, size_t floatsPerVertex) {
    if (m_vertices.size () < quads * 4 * floatsPerVertex) {
	m_vertices.resize (quads * 4 * floatsPerVertex);
    }
    if (m_indices.size () < quads * 6) {
	m_indices.resize (quads * 6);
    }
}

CParticle::~CParticle () {
    delete m_pass;
    for (const auto& extra : m_extraPasses) {
	glDeleteVertexArrays (1, &extra->vao);
    }

    if (m_vao != 0) {
	glDeleteVertexArrays (1, &m_vao);
    }
    if (m_vbo != 0) {
	glDeleteBuffers (1, &m_vbo);
    }
    if (m_ebo != 0) {
	glDeleteBuffers (1, &m_ebo);
    }

    m_vertices.clear ();
    m_indices.clear ();
}

void CParticle::setup () {
    if (m_initialized) {
	return;
    }

    this->updateObjectTransform ();

    // Load particle material constants
    if (m_particle.material && m_particle.material->material && !m_particle.material->material->passes.empty ()) {
	auto& firstPass = *m_particle.material->material->passes.begin ();

	// REFRACT strength; without it every refracting particle used the shader default 0.05
	// (3351179520's droplets ask for 0.01 and drew hard rings at 5x)
	auto refractIt = firstPass->constants.find ("ui_editor_properties_refract_amount");
	if (refractIt != firstPass->constants.end ()) {
	    m_refractAmount = refractIt->second->value->getFloat ();
	}
    }

    // Texture is resolved by CRenderable base class; read spritesheet data.
    // TextureParser computes spritesheet grid from TEXS frame data (animated textures)
    // or .tex-json metadata (static textures). For GIF-style animated textures (separate
    // GL texture per frame), the parser returns 0 cols/rows since a 1x1 grid can't hold
    // all frames — so no SPRITESHEET mode is needed (frame switching happens via texture ID).
    if (const auto texture = getTexture ()) {
	m_spritesheetCols = static_cast<int> (texture->getSpritesheetCols ());
	m_spritesheetRows = static_cast<int> (texture->getSpritesheetRows ());
	m_spritesheetFrames = static_cast<int> (texture->getSpritesheetFrames ());
	m_spritesheetDuration = texture->getSpritesheetDuration ();
    }
    setupSpritesheetGeometry ();

    setupEmitters ();
    setupInitializers ();
    setupOperators ();
    setupPass ();

    // Setup control points (max 8)
    m_controlPoints.resize (8);
    for (const auto& cp : m_particle.controlPoints) {
	if (cp.id >= 0 && cp.id < 8) {
	    m_controlPoints[cp.id].offset = cp.offset;
	    // Link to mouse if either flags bit 0 is set
	    m_controlPoints[cp.id].linkMouse = (cp.flags & 1) != 0;
	    m_controlPoints[cp.id].worldSpace = (cp.flags & 2) != 0;

	}
    }

    setupChildren ();

    m_initialized = true;
}

void CParticle::render () {
    if (!m_initialized || !m_particle.visible->value->getBool ()) {
	return;
    }

    const auto renderChildren = [this] () {
	for (auto& child : m_children) {
	    if (child.isEventDeath) {
		for (auto& inst : child.active) {
		    inst->render ();
		}
	    } else if (child.system) {
		child.system->render ();
	    }
	}
    };

    // an eventfollow, static, or eventdeath child is stepped by its parent's update() and only draws here
    if (m_follow != nullptr || m_staticParent != nullptr || m_eventParent != nullptr) {
	if (m_particleCount > 0 && m_particle.material) {
	    m_useRopeRenderer ? renderRope () : renderSprites ();
	}
	if (m_staticParent != nullptr || m_eventParent != nullptr) {
	    renderChildren ();
	}
	return;
    }

    // Initialize time on first render to avoid huge dt spike. A flag, not m_time == 0: g_SceneTime is
    // 0.0 on the first frame, so that test passed twice and every starttime warm-up ran twice
    // (wallpaper/PROGRESS.md session 30)
    if (!m_started) {
	m_started = true;
	m_time = g_SceneTime;
	// "starttime": WE starts the system already this many seconds old, so slow falling snow
	// (3366554210, starttime 15) fills the screen from the first frame instead of entering from
	// one edge. The time the operators see runs up to now
	// The warm-up is starttime seconds of simulation time, NOT scaled by the instanceoverride
	// rate timescale. Real WE draws 1444077782's "Light shafts 0" (starttime 10, rate 0.01)
	// from the first frame; a rate-scaled warm-up (session 16, tuned against an old
	// linux-wallpaperengine render mistaken for WE) never emits it (wallpaper/PROGRESS.md
	// session 30)
	startUp (g_SceneTime);
	// Skip update on first frame to avoid weird initial burst
	// This ensures all particles start from a clean state
	if (m_useRopeRenderer) {
	    renderRope ();
	} else {
	    renderSprites ();
	}
	renderChildren ();
	return;
    }

    // Update particles
    float dt = static_cast<float> (g_SceneTime - m_time);
    m_time = g_SceneTime;

    if (dt > 0.0f) {
	// Cap dt to prevent simulation instability
	// Also provides more consistent behavior across different FPS
	dt = std::min (dt, 0.1f);
	// instanceoverride "rate" is WE's simulation timescale: the particle object multiplies its
	// frame time by it, clamped to >= 0.01, before stepping the system and its children
	// (FUN_140230650). It is not an emission rate
	dt *= std::max (0.01f, m_particle.instanceOverride.rate->value->getFloat ());
	update (dt);
    }

    // Render particles
    if (m_particleCount > 0 && m_particle.material) {
	if (m_useRopeRenderer) {
	    renderRope ();
	} else {
	    renderSprites ();
	}
    }
    renderChildren ();
}

void CParticle::updateControlPoints () {
    // WE (FUN_14022bd40): an instanceoverride "controlpointN" replaces the preset's offset, except on a point the
    // cursor drives. A world-space point (flags & 2) is in scene coordinates, (0, 0) at the canvas's bottom left
    // corner, and goes through the inverse of the system's matrix: 3446971952 strings its lightning from the
    // swordsman's hand to "877 0 0". Point 0 of a world-space system stays local
    const auto& overrides = m_particle.instanceOverride.controlPoints;
    const bool perspective = getScene ().getScene ().camera.projection.isPerspective;
    bool matrices = false;

    for (size_t i = 0; i < m_controlPoints.size (); i++) {
	auto& cp = m_controlPoints[i];
	if (cp.linkMouse) {
	    continue;
	}
	glm::vec3 position = overrides[i] ? overrides[i]->value->getVec3 () : cp.offset;
	position.y = -position.y;
	if (cp.worldSpace && !(i == 0 && isWorldSpace ())) {
	    if (!matrices) {
		this->updateMatrices ();
		matrices = true;
	    }
	    if (!perspective) {
		position.x -= getScene ().getWidth () / 2.0f;
		position.y += getScene ().getHeight () / 2.0f;
	    }
	    const auto local = glm::vec3 (m_modelMatrixInverse * glm::vec4 (position, 1.0f));
	    // a zero scale has no inverse
	    if (!std::isfinite (local.x) || !std::isfinite (local.y) || !std::isfinite (local.z)) {
		continue;
	    }
	    position = local;
	}
	cp.position = position;
    }
}

void CParticle::update (float dt) {
    m_simTime += dt;
    m_lastStep = dt;
    // a script can move the object or a parent: 3232289987's 2953 only gets its place from one
    this->updateObjectTransform ();
    const float screenWidth = static_cast<float> (getScene ().getWidth ());
    const float screenHeight = static_cast<float> (getScene ().getHeight ());

    this->updateControlPoints ();

    // Update control points with mouse position
    const glm::vec2* mousePos = getScene ().getMousePositionNormalized ();
    if (mousePos && std::ranges::any_of (m_controlPoints, &ControlPointData::linkMouse)) {
	// The whole model matrix, not the object's own origin: a static child's origin is 0 0 0, so it drew
	// the cursor half a scene off (3446971952's trail flames sat in the top right corner with the cursor
	// at the centre), and a scaled or rotated system missed the cursor by its scale
	this->updateMatrices ();

	for (auto& cp : m_controlPoints) {
	    if (cp.linkMouse) {
		// Convert mouse position from normalized [0,1] to centered screen space
		glm::vec3 position;
		position.x = (mousePos->x * screenWidth) - (screenWidth / 2.0f);
		position.y = (screenHeight / 2.0f) - (mousePos->y * screenHeight);
		position.z = 0.0f;

		// Into the particle's own space; a zero scale has no inverse
		const auto local = glm::vec3 (m_modelMatrixInverse * glm::vec4 (position, 1.0f));
		const bool valid = std::isfinite (local.x) && std::isfinite (local.y) && std::isfinite (local.z);
		cp.position = (valid ? local : position - m_transformedOrigin)
		    + cp.offset * glm::vec3 (1.0f, -1.0f, 1.0f);
	    }
	}
    }

    // Emit particles (an eventfollow child emits from each live parent particle, see emitFollowing)
    if (m_follow != nullptr) {
	emitFollowing (dt);
    } else {
	const uint32_t firstNew = m_particleCount;
	if (m_pendingEmit > 0) {
	    m_forcedEmit = std::exchange (m_pendingEmit, 0);
	    for (auto& emitter : m_emitters) {
		emitter (m_particles, m_particleCount, 0.0f);
	    }
	    m_forcedEmit = 0;
	}
	if (!isPaused ()) {
	    for (auto& emitter : m_emitters) {
		emitter (m_particles, m_particleCount, dt);
	    }
	}
	for (uint32_t i = firstNew; i < m_particleCount; i++) {
	    m_particles[i].uid = ++m_nextUid;
	    for (auto& child : m_children) {
		if (child.isStatic || child.isEventDeath || !child.system) {
		    continue;
		}
		if (child.probability < 1.0f
		    && WallpaperEngine::Maths::randomFloat (m_rng, 0.0f, 1.0f) >= child.probability) {
		    continue;
		}
		// a child's maxcount caps how many parent particles it follows at once
		if (child.system->m_followers.size () >= child.maxCount) {
		    continue;
		}
		child.system->m_followers.push_back ({ .uid = m_particles[i].uid, .emitters = child.system->m_emitters });
	    }
	}
    }

    // Update particle age
    for (uint32_t i = 0; i < m_particleCount; i++) {
	m_particles[i].age += dt;
    }

    // WE's step copies every particle's spawn alpha back before the operators run (memcpy +0x310 <- +0x330 in
    // FUN_14023fbc0), then each alpha operator multiplies it (alphafade op 3: alpha *= fade). So stacked alpha
    // operators compound: 2250845956's smoke1 (oscillatealpha, alphafade 2/2, alphafade 0.5/0.5, alphachange)
    // was drawn at the last operator's alpha alone, a bright plume WE barely shows
    for (uint32_t i = 0; i < m_particleCount; i++) {
	m_particles[i].alpha = m_particles[i].initial.alpha;
    }

    // Apply operators to living particles (including alphafade)
    for (auto& op : m_operators) {
	op (m_particles, m_particleCount, m_controlPoints, static_cast<float> (m_simTime), dt);
    }
    // WPE_PT_TRACE=1: per-frame screen position (4K, y from bottom) of every live particle.
    static const bool kTrace = getenv ("WPE_PT_TRACE") != nullptr;
    if (kTrace && m_follow == nullptr) {
	for (uint32_t i = 0; i < m_particleCount; i++) {
	    const auto& p = m_particles[i];
	    if (!p.alive) continue;
	    glm::vec4 c = m_mvpMatrix * glm::vec4 (p.position, 1.0f);
	    fprintf (stderr, m_follow ? "PTRACEC %d %d %.3f %.3f %.1f %.1f\n" : m_staticParent ? "PTRACES %d %d %.3f %.3f %.1f %.1f\n" : "PTRACE %d %d %.3f %.3f %.1f %.1f\n", m_particle.id, i, m_time, p.age,
		     (c.x / c.w * 0.5f + 0.5f) * 3840.0f, (0.5f - c.y / c.w * 0.5f) * 2160.0f);
	}
    }

    // Update animation frames
    for (uint32_t i = 0; i < m_particleCount; i++) {
	auto& p = m_particles[i];

	if (m_spritesheetFrames > 0) {
	    float lifetimePos = p.getLifetimePos ();
	    float animSpeed = m_particle.sequenceMultiplier > 0.0f ? m_particle.sequenceMultiplier : 1.0f;

	    if (m_particle.animationMode == "randomframe") {
		if (p.frame < 0.0f) {
		    static const bool fixedFrames = getenv ("WPE_SEED") != nullptr;
		    std::mt19937 particleRng (
			fixedFrames ? i : static_cast<std::mt19937::result_type> (reinterpret_cast<uintptr_t> (&p))
		    );
		    std::uniform_int_distribution<int> dist (0, m_spritesheetFrames - 1);
		    p.frame = static_cast<float> (dist (particleRng));
		}
	    } else if (m_particle.animationMode == "once") {
		p.frame = std::min (
		    lifetimePos * m_spritesheetFrames * animSpeed, static_cast<float> (m_spritesheetFrames - 1)
		);
	    } else {
		// "sequence" (the default) spreads the whole sheet over each particle's lifetime,
		// sequencemultiplier times (docs.wallpaperengine.io, particle sprite sheets). The
		// sheet's own duration is for animated images: 3409595232's fog (fog3, 64 frames
		// in 1 s) on 3-5 s particles flickered through every second, a fast "wind"
		p.frame = std::fmod (
		    lifetimePos * m_spritesheetFrames * animSpeed, static_cast<float> (m_spritesheetFrames)
		);
	    }
	}
    }

    if (m_ropeTrail) {
	updateRopeTrails (dt);
    }

    // Remove dead particles with order-preserving compaction.
    // Particles only die from natural lifetime expiry (age >= lifetime).
    // We never kill based on size — particles may fade in/out with oscillating size.
    // Compaction preserves spawn order so array index 0 is always the oldest particle.
    uint32_t writeIdx = 0;
    for (uint32_t readIdx = 0; readIdx < m_particleCount; readIdx++) {
	if (m_particles[readIdx].isAlive ()) {
	    if (writeIdx != readIdx) {
		m_particles[writeIdx] = m_particles[readIdx];
	    }
	    writeIdx++;
	} else {
	    spawnEventDeath (m_particles[readIdx].position);
	}
    }
    m_particleCount = writeIdx;

    if (m_follow != nullptr) {
	followParent ();
    }
    // a system with no particles never draws, and only drawing filled its matrix: its children sat at the
    // canvas centre (3369640131's glow, whose ring 275 only emits with music playing)
    if (!m_children.empty ()) {
	this->updateMatrices ();
    }
    if (m_warmingUp) {
	// WE 2.9.23 steps children where it draws (FUN_14020a5a0), so a warm-up only ages the system itself:
	// 3726523866's snow (starttime 15, rate 0.19) starts without its fog
	for (auto& child : m_children) {
	    if (child.system && child.system->m_follow != nullptr) {
		std::erase_if (child.system->m_followers, [this] (const Follower& follower) {
		    return std::none_of (
			m_particles.begin (), m_particles.begin () + m_particleCount,
			[&follower] (const ParticleInstance& p) { return p.uid == follower.uid && p.isAlive (); }
		    );
		});
	    }
	}
	return;
    }
    for (auto& child : m_children) {
	if (child.isEventDeath) {
	    for (size_t i = 0; i < child.active.size ();) {
		auto& inst = child.active[i];
		inst->updateMatrices ();
		inst->m_time = m_time;
		inst->update (dt);
		if (inst->isEventFinished ()) {
		    child.pool.push_back (std::move (inst));
		    child.active.erase (child.active.begin () + static_cast<long> (i));
		} else {
		    i++;
		}
	    }
	    continue;
	}
	if (child.isStatic) {
	    // its emitters read its model matrix, which hangs off this one (also during starttime warm-up)
	    child.system->updateMatrices ();
	}
	child.system->m_time = m_time;
	child.system->update (dt);
    }
}

// ========== CHILDREN ==========

namespace {
glm::mat4 childLocalMatrix (const ParticleChild& child) {
    // same order as updateMatrices: translate, rotate -z, y, -x, scale. Angles in radians like the object's.
    glm::mat4 local = glm::translate (glm::mat4 (1.0f), child.origin);
    local = glm::rotate (local, -child.angles.z, glm::vec3 (0, 0, 1));
    local = glm::rotate (local, child.angles.y, glm::vec3 (0, 1, 0));
    local = glm::rotate (local, -child.angles.x, glm::vec3 (1, 0, 0));
    return glm::scale (local, child.scale);
}
} // namespace

void CParticle::setupChildren () {
    for (const auto& child : m_particle.children) {
	const bool isStatic = child.type == "static";
	const bool isEventDeath = child.type == "eventdeath";
	if ((child.type != "eventfollow" && !isStatic && !isEventDeath) || !child.data || !child.data->material) {
	    sLog.debug ("Particle child not drawn (type ", child.type, "): ", child.particleFile);
	    continue;
	}
	const uint32_t maxCount = child.maxCount > 0 ? static_cast<uint32_t> (child.maxCount) : DEFAULT_MAX_PARTICLES;
	if (isEventDeath) {
	    m_children.push_back ({
		.data = child.data.get (),
		.baseLocal = childLocalMatrix (child),
		.probability = child.probability,
		.maxCount = maxCount,
		.isEventDeath = true,
	    });
	    continue;
	}
	auto system = std::make_unique<CParticle> (getScene (), *child.data);
	if (isStatic) {
	    system->m_childLocal = childLocalMatrix (child);
	    system->m_staticParent = this;
	} else {
	    system->m_follow = this;
	    // one emitter set per followed parent particle, each with the child's own maxcount
	    const uint32_t instances = std::min (maxCount, m_maxParticles);
	    system->resizePool (
		static_cast<uint32_t> (
		    std::min<uint64_t> (static_cast<uint64_t> (system->m_maxParticles) * std::max (1u, instances), INT32_MAX)
		)
	    );
	}
	system->setup ();
	m_children.push_back ({
	    .system = std::move (system),
	    .probability = child.probability,
	    .maxCount = maxCount,
	    .isStatic = isStatic,
	    .restartsWithPeriod = (child.flags & 2) != 0,
	});
    }
}

void CParticle::spawnEventDeath (const glm::vec3& deadPosition) {
    bool updatedMatrices = false;
    for (auto& child : m_children) {
	if (!child.isEventDeath || child.data == nullptr || child.active.size () >= child.maxCount) {
	    continue;
	}
	if (child.probability < 1.0f
	    && WallpaperEngine::Maths::randomFloat (m_rng, 0.0f, 1.0f) > child.probability) {
	    continue;
	}
	if (!updatedMatrices) {
	    updateMatrices ();
	    updatedMatrices = true;
	}

	std::unique_ptr<CParticle> inst;
	if (!child.pool.empty ()) {
	    inst = std::move (child.pool.back ());
	    child.pool.pop_back ();
	    inst->resetForRespawn ();
	} else {
	    inst = std::make_unique<CParticle> (getScene (), *child.data);
	    inst->m_eventParent = this;
	    inst->setup ();
	}

	// WE FUN_14022a360: if parent is world-space, child spawns at parent's world position without
	// parent's rotation/scale; if parent is object-space, child inherits parent's transform matrix
	if (isWorldSpace ()) {
	    const glm::vec3 worldPos = glm::vec3 (m_modelMatrix * glm::vec4 (deadPosition, 1.0f));
	    inst->m_childLocal = glm::translate (glm::mat4 (1.0f), worldPos) * child.baseLocal;
	} else {
	    inst->m_childLocal = glm::translate (glm::mat4 (1.0f), deadPosition) * child.baseLocal;
	}
	inst->m_time = m_time;
	inst->startUp (m_time);

	child.active.push_back (std::move (inst));
    }
}

void CParticle::play () {
    m_paused = false;
    if (isEventFinished ()) {
	resetForRespawn ();
    }
}

void CParticle::stop () {
    m_paused = true;
    m_pendingEmit = 0;
    clearParticles ();
}

bool CParticle::isPlaying () const {
    if (!isPaused ()) {
	return !isEventFinished ();
    }
    return m_particleCount > 0 || std::ranges::any_of (m_children, [] (const EventChild& child) {
	return !child.active.empty () || (child.system && child.system->m_particleCount > 0);
    });
}

void CParticle::clearParticles () {
    m_particleCount = 0;
    for (auto& child : m_children) {
	std::ranges::move (child.active, std::back_inserter (child.pool));
	child.active.clear ();
	if (child.system) {
	    child.system->m_followers.clear ();
	    child.system->clearParticles ();
	}
    }
}

void CParticle::resetForRespawn () {
    m_particleCount = 0;
    m_simTime = 0.0;
    m_ropeTrailTimer = 0.0f;
    m_started = false;
    m_emitters.clear ();
    setupEmitters ();
    m_operators.clear ();
    setupOperators ();
    for (auto& child : m_children) {
	if (child.isEventDeath) {
	    for (auto& inst : child.active) {
		child.pool.push_back (std::move (inst));
	    }
	    child.active.clear ();
	} else if (child.system) {
	    child.system->m_followers.clear ();
	    child.system->resetForRespawn ();
	}
    }
}

bool CParticle::hasActiveEmitters () const {
    if (m_simTime <= 0.0) {
	return true;
    }
    const double simTime = m_simTime;
    for (const auto& emitter : m_particle.emitters) {
	if (emitter.rate > 0.0f) {
	    if (emitter.duration <= 0.0f || simTime < static_cast<double> (emitter.delay + emitter.duration)) {
		return true;
	    }
	} else if (emitter.instantaneous > 0) {
	    const bool periodic = (emitter.flags & 4) != 0
		&& (emitter.duration <= 0.0f || simTime < static_cast<double> (emitter.delay + emitter.duration));
	    // the step a delay runs out in emits nothing yet, the burst is the next one's (emissionCount)
	    const bool owed = emitter.delay > 0.0f && simTime - m_lastStep <= static_cast<double> (emitter.delay) + 1e-4;
	    if (periodic || owed || simTime <= static_cast<double> (emitter.delay)) {
		return true;
	    }
	}
    }
    return false;
}

bool CParticle::isEventFinished () const {
    if (m_particleCount > 0 || hasActiveEmitters ()) {
	return false;
    }
    for (const auto& child : m_children) {
	if (child.isEventDeath) {
	    for (const auto& inst : child.active) {
		if (!inst->isEventFinished ()) {
		    return false;
		}
	    }
	} else if (child.system) {
	    const bool childBusy = child.system->m_follow != nullptr
		? child.system->m_particleCount > 0
		: !child.system->isEventFinished ();
	    if (childBusy) {
		return false;
	    }
	}
    }
    return true;
}

// WPE_EF_MODEL picks how a follower particle moves once spawned (a = pinned to its parent at an
// offset its own movement integrates, b = parent's velocity added at spawn then free, c = free)
static char efModel () {
    static const char m = [] {
	const char* e = getenv ("WPE_EF_MODEL");
	return e && *e ? *e : 'a';
    }();
    return m;
}

void CParticle::emitFollowing (float dt) {
    // WE eventfollow: the child's emitters run at each live parent particle, every frame, each
    // copy on its own clock (rate emitters make trails, an instantaneous one a single halo)
    const auto& parents = m_follow->m_particles;
    const uint32_t parentCount = m_follow->m_particleCount;
    const uint32_t perInstance = m_particle.maxCount > 0 ? m_particle.maxCount : DEFAULT_MAX_PARTICLES;
    static const bool kTint = getenv ("WPE_CHILD_TINT") != nullptr;
    for (size_t f = 0; f < m_followers.size ();) {
	auto& follower = m_followers[f];
	const ParticleInstance* parent = nullptr;
	for (uint32_t j = 0; j < parentCount; j++) {
	    if (parents[j].uid == follower.uid && parents[j].isAlive ()) {
		parent = &parents[j];
		break;
	    }
	}
	if (parent == nullptr) {
	    m_followers.erase (m_followers.begin () + static_cast<long> (f));
	    continue;
	}
	uint32_t live = 0;
	for (uint32_t i = 0; i < m_particleCount; i++) {
	    live += m_particles[i].followUid == follower.uid ? 1 : 0;
	}
	if (live < perInstance) {
	    const uint32_t firstNew = m_particleCount;
	    for (auto& emitter : follower.emitters) {
		emitter (m_particles, m_particleCount, dt);
	    }
	    for (uint32_t i = firstNew; i < m_particleCount; i++) {
		auto& p = m_particles[i];
		p.followUid = follower.uid;
		p.followOffset = parent->position;
		p.position += parent->position;
		if (efModel () == 'b') {
		    p.velocity += parent->velocity;
		}
		if (kTint) {
		    p.color = p.initial.color = glm::vec3 (1.0f, 0.0f, 0.0f);
		}
	    }
	}
	f++;
    }
}

void CParticle::followParent () {
    // model a: carry each particle along by its parent's movement since the last frame (followOffset
    // holds the parent's position then), and drop it when the parent goes. b and c leave it free
    if (efModel () != 'a') {
	return;
    }
    const auto& parents = m_follow->m_particles;
    const uint32_t parentCount = m_follow->m_particleCount;
    uint32_t writeIdx = 0;
    for (uint32_t i = 0; i < m_particleCount; i++) {
	auto& p = m_particles[i];
	bool found = false;
	for (uint32_t j = 0; j < parentCount; j++) {
	    if (parents[j].uid == p.followUid && parents[j].isAlive ()) {
		p.position += parents[j].position - p.followOffset;
		p.followOffset = parents[j].position;
		found = true;
		break;
	    }
	}
	if (!found) {
	    continue;
	}
	if (writeIdx != i) {
	    m_particles[writeIdx] = p;
	}
	writeIdx++;
    }
    m_particleCount = writeIdx;

    static const bool kTrace = getenv ("WPE_PT_TRACE") != nullptr;
    if (kTrace) {
	const glm::mat4& mvp = m_follow->m_mvpMatrix;
	for (uint32_t i = 0; i < m_particleCount; i++) {
	    glm::vec4 c = mvp * glm::vec4 (m_particles[i].position, 1.0f);
	    fprintf (stderr, "PTRACEC %d %d %.3f %.3f %.1f %.1f\n", m_particle.id, i, m_time, m_particles[i].age,
		     (c.x / c.w * 0.5f + 0.5f) * 3840.0f, (0.5f - c.y / c.w * 0.5f) * 2160.0f);
	}
    }
}

const Particle& CParticle::getParticle () const { return m_particle; }

const float& CParticle::getAlpha () const { return m_particle.instanceOverride.alpha->value->getFloat (); }

const glm::vec3& CParticle::getColor () const {
    static const glm::vec3 defaultColor (1.0f);
    if (m_particle.instanceOverride.color && m_particle.instanceOverride.color->value) {
	return m_particle.instanceOverride.color->value->getVec3 ();
    }
    return defaultColor;
}

const glm::vec4& CParticle::getColor4 () const {
    static const glm::vec4 defaultColor (1.0f);
    if (m_particle.instanceOverride.color && m_particle.instanceOverride.color->value) {
	return m_particle.instanceOverride.color->value->getVec4 ();
    }
    return defaultColor;
}

const glm::vec3& CParticle::getCompositeColor () const { return getColor (); }

// ========== EMITTERS ==========

namespace {
float audioResponse (
    const Wallpapers::CScene& scene, int mode, const glm::vec2& bounds, float exponent, int freqStart, int freqEnd
) {
    if (mode == 0) {
	return 1.0f;
    }

    // WE wallpaper64.exe FUN_14022a8a0: modes 1/2/3 take the max of left / right / (left+right)/2 over
    // [frequencyStart..frequencyEnd] (0..15); other non-zero modes leave peak at 0. PlaybackRecorder is mono.
    float peak = 0.0f;
    if (mode >= 1 && mode <= 3) {
	const auto& spectrum = scene.getAudioContext ().getRecorder ().audio16;
	int lo = std::clamp (freqStart, 0, 15);
	int hi = std::clamp (freqEnd, 0, 15);
	if (hi < lo) {
	    std::swap (lo, hi);
	}
	for (int i = lo; i <= hi; i++) {
	    peak = std::max (peak, spectrum[i]);
	}
    }

    float t = 0.0f;
    if (bounds.y != bounds.x) {
	t = std::clamp ((peak - bounds.x) / (bounds.y - bounds.x), 0.0f, 1.0f);
    } else if (peak > bounds.x) {
	t = 1.0f;
    }

    const float smooth = t * t * (3.0f - 2.0f * t);
    const float shaped = std::pow (smooth, exponent);
    return std::isfinite (shaped) ? std::clamp (shaped, 0.0f, 1.0f) : 0.0f;
}

float emitterAudioResponse (const Wallpapers::CScene& scene, const ParticleEmitter& emitter) {
    return audioResponse (
	scene, emitter.audioProcessingMode, emitter.audioProcessingBounds,
	static_cast<float> (emitter.audioProcessingExponent), emitter.audioProcessingFrequencyStart,
	emitter.audioProcessingFrequencyEnd
    );
}
} // namespace

void CParticle::setupEmitters () {
    for (const auto& emitter : m_particle.emitters) {
	EmitterFunc func;

	if (emitter.name == "boxrandom") {
	    func = createBoxEmitter (emitter);
	} else if (emitter.name == "sphererandom") {
	    func = createSphereEmitter (emitter);
	} else {
	    sLog.out ("Unknown emitter type: ", emitter.name);
	    continue;
	}

	if (func) {
	    m_emitters.push_back (std::move (func));
	}
    }
}

uint32_t CParticle::emissionCount (const ParticleEmitter& emitter, EmitterClock& clock, uint32_t count, float dt) {
    // WE 2.9.23 FUN_140211990, the same for every emitter shape. emitParticles () ignores the timers
    if (m_forcedEmit > 0) {
	return m_forcedEmit;
    }
    if (clock.finished) {
	return 0;
    }
    if (clock.delay > 0.0f) {
	clock.delay -= dt;
	return 0;
    }

    uint32_t toEmit = 0;
    if (count < m_maxParticles) {
	// "rate" is multiplied by instanceoverride "count"; override "rate" is a timescale on the whole system
	// instead (see render ()). Read every frame: a script can drive it
	const float countOverride = m_particle.instanceOverride.count->value->getFloat ();
	float rate = emitter.rate * countOverride * emitterAudioResponse (getScene (), emitter);

	// flag 4: periods of emission with pauses between them, on one timer: above 0 a period runs, below 0 a pause
	const bool periodic = (emitter.flags & 4) != 0;
	if (periodic && clock.period > 0.0f) {
	    clock.period -= dt;
	    if (clock.period < 0.0f) {
		clock.period = -WallpaperEngine::Maths::randomFloat (
		    m_rng, std::min (emitter.minPeriodicDelay, emitter.maxPeriodicDelay), emitter.maxPeriodicDelay
		);
	    }
	} else if (periodic) {
	    clock.period += dt;
	    if (clock.period < 0.0f) {
		rate = 0.0f;
	    } else {
		clock.period = WallpaperEngine::Maths::randomFloat (
		    m_rng, std::min (emitter.minPeriodicDuration, emitter.maxPeriodicDuration),
		    emitter.maxPeriodicDuration
		);
		clock.instantaneous = emitter.instantaneous;
		clock.emittedInPeriod = 0;
		this->startPeriod ();
	    }
	}

	// a burst counts against the rate: nothing more comes until the rate has caught up with it
	toEmit = std::exchange (clock.instantaneous, 0u);
	clock.pending += rate * dt - static_cast<float> (toEmit);
	const float due = clock.pending + static_cast<float> (toEmit);
	if (due >= 1.0f) {
	    auto fromRate = static_cast<uint32_t> (due);
	    clock.pending -= static_cast<float> (fromRate);
	    // flag 2: at most one per frame, the rest is dropped. Prevents rope artifacts
	    if ((emitter.flags & 2) != 0) {
		fromRate = 1;
	    }
	    if (periodic && emitter.maxToEmitPerPeriod > 0) {
		const auto cap = static_cast<uint32_t> (
		    std::max (0.0f, static_cast<float> (emitter.maxToEmitPerPeriod) * countOverride)
		);
		fromRate = std::min (fromRate, cap - std::min (cap, clock.emittedInPeriod));
		clock.emittedInPeriod += fromRate;
	    }
	    toEmit += fromRate;
	}
    }

    if (emitter.duration > 0.0f) {
	clock.duration -= dt;
	clock.finished = clock.duration <= 0.0f;
    }
    return toEmit;
}

void CParticle::startPeriod () {
    // WE 2.9.23 FUN_1402097f0: a new period restarts the children with flag 2 (a thunderbolt's glow)
    m_periodStarts++;
    for (auto& child : m_children) {
	if (child.restartsWithPeriod && child.system) {
	    child.system->restartEmitters ();
	}
    }
}

void CParticle::restartEmitters () {
    // WE 2.9.23 FUN_140209710: clocks and sequences start over, living particles stay
    m_simTime = 0.0;
    m_emitters.clear ();
    setupEmitters ();
    m_restarts++;
    for (auto& child : m_children) {
	if (child.system) {
	    child.system->restartEmitters ();
	}
    }
}

EmitterFunc CParticle::createBoxEmitter (const ParticleEmitter& emitter) {
    glm::vec3 transformedEmitterOrigin = emitter.origin;
    transformedEmitterOrigin.y = -transformedEmitterOrigin.y;

    int controlPointIndex = emitter.controlPoint;
    if (controlPointIndex == -1 && !m_particle.controlPoints.empty ()) {
	const auto& cp0 = m_particle.controlPoints[0];
	if ((cp0.flags & 1) != 0) {
	    controlPointIndex = 0;
	}
    }

    glm::vec3 flippedDirections = emitter.directions;
    flippedDirections.y = -flippedDirections.y;

    return
	[this, emitter, transformedEmitterOrigin, controlPointIndex, flippedDirections,
	 clock = EmitterClock (emitter)] (std::vector<ParticleInstance>& particles, uint32_t& count, float dt) mutable {
	    const uint32_t toEmit = this->emissionCount (emitter, clock, count, dt);

	    // Emit particles
	    for (uint32_t i = 0; i < toEmit && reserveParticle (particles, count); i++) {
		auto& p = particles[count];

		// World-space systems take the origin as a scene-space offset, as in createSphereEmitter
		glm::vec3 spawnOrigin = isWorldSpace ()
		    ? glm::mat3 (m_modelMatrixInverse) * transformedEmitterOrigin
		    : transformedEmitterOrigin;
		if (controlPointIndex >= 0 && controlPointIndex < static_cast<int> (m_controlPoints.size ())) {
		    spawnOrigin += m_controlPoints[controlPointIndex].position;
		}

		// WE's formula (FUN_1402378a0, emitter type 2): "directions" scales how far between
		// distancemin and distancemax each axis goes, so the hollow middle keeps its size.
		// Direction 0 pins the axis.
		glm::vec3 randomPos (0.0f);
		for (int axis = 0; axis < 3; axis++) {
		    const float t
			= WallpaperEngine::Maths::randomFloat (m_rng, -1.0f, 1.0f) * flippedDirections[axis];
		    if (t != 0.0f) {
			randomPos[axis] = std::copysign (
			    glm::mix (emitter.distanceMin[axis], emitter.distanceMax[axis], std::abs (t)), t
			);
		    }
		}

		p.position = spawnOrigin + randomPos;

		// Emitter does not set velocity - initializers handle that
		p.velocity = glm::vec3 (0.0f);
		p.acceleration = glm::vec3 (0.0f);
		p.rotation = glm::vec3 (0.0f);
		p.angularVelocity = glm::vec3 (0.0f);
		p.angularAcceleration = glm::vec3 (0.0f);

		p.color = this->spawnColor ();
		p.alpha = 1.0f * m_particle.instanceOverride.alpha->value->getFloat ();
		p.size = 20.0f * m_particle.instanceOverride.size->value->getFloat ();
		p.lifetime = 1.0f * m_particle.instanceOverride.lifetime->value->getFloat ();
		p.age = 0.0f;
		p.alive = true;
		p.frame = -1.0f;
		p.trailCount = 0;

		p.initial.color = p.color;
		p.initial.alpha = p.alpha;
		p.initial.size = p.size;
		p.initial.lifetime = p.lifetime;

		// Reset oscillator state for reused particles
		p.oscillateAlpha = {};
		p.oscillateSize = {};
		p.oscillatePosition = {};

		// Apply initializers
		for (auto& init : m_initializers) {
		    init (p);
		}

		count++;
	    }
	};
}

EmitterFunc CParticle::createSphereEmitter (const ParticleEmitter& emitter) {
    const DynamicValue* lifetimeOverride = m_particle.instanceOverride.lifetime->value.get ();

    // Convert emitter origin from screen space (Y down) to centered space (Y up)
    glm::vec3 transformedEmitterOrigin = emitter.origin;
    transformedEmitterOrigin.y = -transformedEmitterOrigin.y;

    int controlPointIndex = emitter.controlPoint;

    // Auto-detect control point 0 usage if controlPoint field not specified and CP0 has linkMouse
    if (controlPointIndex == -1 && !m_particle.controlPoints.empty ()) {
	const auto& cp0 = m_particle.controlPoints[0];
	if ((cp0.flags & 1) != 0) { // Bit 0: linkMouse flag
	    controlPointIndex = 0;
	}
    }

    return [this, emitter, transformedEmitterOrigin, controlPointIndex, lifetimeOverride,
	    clock = EmitterClock (emitter)] (std::vector<ParticleInstance>& particles, uint32_t& count, float dt) mutable {
	const uint32_t toEmit = this->emissionCount (emitter, clock, count, dt);

	for (uint32_t i = 0; i < toEmit && reserveParticle (particles, count); i++) {
	    auto& p = particles[count];

	    // Determine spawn origin (control point or emitter origin)
	    // World-space systems (flags & 1) take the emitter origin as a scene-space offset, not turned or
	    // scaled with the object (Frieren 3444010160, flags 1: emitters at (-256,256) under ~176 deg, the
	    // meteors enter 256 px ABOVE each object origin). Particles live in the object's space here, so
	    // un-transform it. Every other system keeps it in object space: 3354366708's feathers
	    // ((350,750) under -2.0 rad) and 1959836574's light shafts (-70 at scale 7.8) land in the wrong
	    // place otherwise. WPE_EMITTER_SCREEN=1 restores the old rule (screen-space for all).
	    static const bool screenForAll = getenv ("WPE_EMITTER_SCREEN") != nullptr;
	    glm::vec3 spawnOrigin = isWorldSpace () || screenForAll
		? glm::mat3 (m_modelMatrixInverse) * transformedEmitterOrigin
		: transformedEmitterOrigin;
	    if (controlPointIndex >= 0 && controlPointIndex < static_cast<int> (m_controlPoints.size ())) {
		spawnOrigin += m_controlPoints[controlPointIndex].position;
	    }

	    // WE's formula (wallpaper64.exe FUN_1402378a0, emitter type 1): a random point in the unit ball is
	    // scaled per axis by "directions"; its direction places the particle and its length picks the
	    // distance between distancemin and distancemax. So unequal directions crowd particles towards the
	    // long axis but never bring one nearer than distancemin. "cone" keeps them around +x.
	    const float cone = -std::cos (emitter.cone * glm::pi<float> ());
	    const float theta = WallpaperEngine::Maths::randomFloat (m_rng, 0.0f, glm::two_pi<float> ());
	    const float axis = glm::mix (cone, 1.0f, WallpaperEngine::Maths::randomFloat (m_rng, 0.0f, 1.0f));
	    const float ball = std::cbrt (WallpaperEngine::Maths::randomFloat (m_rng, 0.0f, 1.0f));
	    const float ring = std::sqrt (std::max (0.0f, 1.0f - axis * axis));
	    glm::vec3 unit
		= glm::vec3 (axis, ring * std::sin (theta), ring * std::cos (theta)) * ball * emitter.directions;
	    const float length = glm::length (unit);
	    unit = length > 0.0f ? unit / length : glm::vec3 (0.0f);

	    // "sign" forces an axis to one side: > 0 positive, < 0 negative, 0 both
	    for (int axisIndex = 0; axisIndex < 3; axisIndex++) {
		if (emitter.sign[axisIndex] != 0) {
		    unit[axisIndex] = std::copysign (unit[axisIndex], static_cast<float> (emitter.sign[axisIndex]));
		}
	    }

	    glm::vec3 randomPos = unit * glm::mix (emitter.distanceMin.x, emitter.distanceMax.x, length);
	    // Y up in WE, down here
	    randomPos.y = -randomPos.y;
	    p.position = spawnOrigin + randomPos;

	    // Emitter speed points away from the origin; with no distance WE picks a random direction instead.
	    p.velocity = glm::vec3 (0.0f);
	    if (emitter.speedMax != 0.0f || emitter.speedMin != 0.0f) {
		glm::vec3 direction = randomPos;
		if (glm::dot (direction, direction) < 0.0001f) {
		    direction = emitter.directions
			* WallpaperEngine::Maths::randomVec3 (m_rng, glm::vec3 (-1.0f), glm::vec3 (1.0f));
		}
		// World-space systems: the direction turns with the object, the speed is in scene units
		if (isWorldSpace ()) {
		    direction = glm::mat3 (m_modelMatrix) * direction;
		}
		if (glm::length (direction) > 0.0f) {
		    const float speed = WallpaperEngine::Maths::randomFloat (m_rng, emitter.speedMin, emitter.speedMax)
			* m_particle.instanceOverride.speed->value->getFloat ();
		    p.velocity = glm::normalize (direction) * speed;
		    if (isWorldSpace ()) {
			p.velocity = glm::mat3 (m_modelMatrixInverse) * p.velocity;
		    }
		}
	    }

	    p.acceleration = glm::vec3 (0.0f);
	    p.rotation = glm::vec3 (0.0f);
	    p.angularVelocity = glm::vec3 (0.0f);
	    p.angularAcceleration = glm::vec3 (0.0f);

	    p.color = this->spawnColor ();
	    p.alpha = 1.0f * m_particle.instanceOverride.alpha->value->getFloat ();
	    p.size = 20.0f * m_particle.instanceOverride.size->value->getFloat ();
	    p.lifetime = lifetimeOverride->getFloat ();
	    p.age = 0.0f;
	    p.alive = true;
	    p.frame = -1.0f;
	    p.trailCount = 0;

	    p.initial.color = p.color;
	    p.initial.alpha = p.alpha;
	    p.initial.size = p.size;
	    p.initial.lifetime = p.lifetime;

	    // Reset oscillator state for reused particles
	    p.oscillateAlpha = {};
	    p.oscillateSize = {};
	    p.oscillatePosition = {};

	    for (auto& init : m_initializers) {
		init (p);
	    }

	    count++;
	}
    };
}

// ========== INITIALIZERS ==========

void CParticle::setupInitializers () {
    for (const auto& initializer : m_particle.initializers) {
	if (!initializer) {
	    continue;
	}

	InitializerFunc func;

	if (initializer->is<ColorRandomInitializer> ()) {
	    func = createColorRandomInitializer (*initializer->as<ColorRandomInitializer> ());
	} else if (initializer->is<HSVColorRandomInitializer> ()) {
	    func = createHSVColorRandomInitializer (*initializer->as<HSVColorRandomInitializer> ());
	} else if (initializer->is<SizeRandomInitializer> ()) {
	    func = createSizeRandomInitializer (*initializer->as<SizeRandomInitializer> ());
	} else if (initializer->is<AlphaRandomInitializer> ()) {
	    func = createAlphaRandomInitializer (*initializer->as<AlphaRandomInitializer> ());
	} else if (initializer->is<LifetimeRandomInitializer> ()) {
	    const auto& lifeInit = *initializer->as<LifetimeRandomInitializer> ();
	    m_uniformLifetimes = (lifeInit.min->value->getFloat () == lifeInit.max->value->getFloat ());
	    func = createLifetimeRandomInitializer (lifeInit);
	} else if (initializer->is<VelocityRandomInitializer> ()) {
	    func = createVelocityRandomInitializer (*initializer->as<VelocityRandomInitializer> ());
	} else if (initializer->is<RotationRandomInitializer> ()) {
	    func = createRotationRandomInitializer (*initializer->as<RotationRandomInitializer> ());
	} else if (initializer->is<AngularVelocityRandomInitializer> ()) {
	    func = createAngularVelocityRandomInitializer (*initializer->as<AngularVelocityRandomInitializer> ());
	} else if (initializer->is<TurbulentVelocityRandomInitializer> ()) {
	    func = createTurbulentVelocityRandomInitializer (*initializer->as<TurbulentVelocityRandomInitializer> ());
	} else if (initializer->is<MapSequenceAroundControlPointInitializer> ()) {
	    func = createMapSequenceAroundControlPointInitializer (
		*initializer->as<MapSequenceAroundControlPointInitializer> ()
	    );
	} else if (initializer->is<MapSequenceBetweenControlPointsInitializer> ()) {
	    func = createMapSequenceBetweenControlPointsInitializer (
		*initializer->as<MapSequenceBetweenControlPointsInitializer> ()
	    );
	} else {
	    sLog.out ("Unknown initializer type");
	}

	if (func) {
	    m_initializers.push_back (std::move (func));
	}
    }
}

namespace {
// WE's HSV: h in [0,1), s = (max-min)/max, v = max
glm::vec3 rgbToHsv (const glm::vec3& c) {
    const float mx = std::max ({ c.r, c.g, c.b }), mn = std::min ({ c.r, c.g, c.b }), d = mx - mn;
    if (d < 1e-5f || mx <= 0.0f) {
	return { 0.0f, 0.0f, mx };
    }
    float h;
    if (c.r >= mx) {
	h = (c.g - c.b) / d;
    } else if (c.g >= mx) {
	h = (c.b - c.r) / d + 2.0f;
    } else {
	h = (c.r - c.g) / d + 4.0f;
    }
    h /= 6.0f;
    if (h < 0.0f) {
	h += 1.0f;
    }
    return { h, d / mx, mx };
}

glm::vec3 hsvToRgb (const glm::vec3& hsv) {
    // WE's hsvToRgb (FUN_1401b8c70) wraps via fmod without handling negative hues:
    // negative hues fall outside [0, 6) and contribute only (v - v*s), i.e. black at s=1.
    const float v = hsv.z;
    const float c = v * hsv.y;
    const float h6 = std::fmod (hsv.x * 6.0f, 6.0f);
    const float x = c * (1.0f - std::abs (std::fmod (h6, 2.0f) - 1.0f));
    const float m = v - c;
    glm::vec3 rgb (0.0f);
    if (0.0f <= h6 && h6 < 1.0f) {
	rgb = { c, x, 0.0f };
    } else if (1.0f <= h6 && h6 < 2.0f) {
	rgb = { x, c, 0.0f };
    } else if (2.0f <= h6 && h6 < 3.0f) {
	rgb = { 0.0f, c, x };
    } else if (3.0f <= h6 && h6 < 4.0f) {
	rgb = { 0.0f, x, c };
    } else if (4.0f <= h6 && h6 < 5.0f) {
	rgb = { x, 0.0f, c };
    } else if (5.0f <= h6 && h6 < 6.0f) {
	rgb = { c, 0.0f, x };
    }
    return rgb + glm::vec3 (m);
}

// WE's override colour on a colour initializer: shift the colour by (override - reference) in HSV,
// hue wrapping, saturation and value clamped. A near-grey colour has no hue of its own, so it takes the
// override's (WE 2.9.23, FUN_1401e71b0; 2.8 shifted it too, which turned white under a blue override red)
glm::vec3 shiftColour (const glm::vec3& colour, const glm::vec3& from, const glm::vec3& to) {
    glm::vec3 hsv = rgbToHsv (colour);
    hsv.x = hsv.y < 0.01f ? to.x : glm::fract (hsv.x + (to.x - from.x));
    hsv.y = glm::clamp (hsv.y + (to.y - from.y), 0.0f, 1.0f);
    hsv.z = glm::clamp (hsv.z + (to.z - from.z), 0.0f, 1.0f);
    return hsvToRgb (hsv);
}
} // namespace

CParticle::ColorOverrideState CParticle::resolveColorOverride () const {
    ColorOverrideState state;

    // WE picks the preset's reference colour from the first colour initializer; only if none exists
    // does it fall back to the first colorchange operator's startvalue (FUN_1401c45f0).
    for (const auto& initializer : m_particle.initializers) {
	if (!initializer) {
	    continue;
	}
	if (initializer->is<ColorRandomInitializer> ()) {
	    const auto* cr = initializer->as<ColorRandomInitializer> ();
	    state.reference = (cr->min->value->getVec3 () + cr->max->value->getVec3 ()) * 0.5f;
	    state.hasColor = true;
	    break;
	}
	if (initializer->is<HSVColorRandomInitializer> ()) {
	    const auto* hr = initializer->as<HSVColorRandomInitializer> ();
	    state.reference = hsvToRgb ({
		glm::clamp ((hr->hueMin->value->getFloat () + hr->hueMax->value->getFloat ()) * 0.5f, 0.0f, 1.0f),
		glm::clamp (
		    (hr->saturationMin->value->getFloat () + hr->saturationMax->value->getFloat ()) * 0.5f, 0.0f, 1.0f
		),
		glm::clamp ((hr->valueMin->value->getFloat () + hr->valueMax->value->getFloat ()) * 0.5f, 0.0f, 1.0f),
	    });
	    state.hasColor = true;
	    break;
	}
    }

    if (!state.hasColor) {
	for (const auto& op : m_particle.operators) {
	    if (!op) {
		continue;
	    }
	    if (op->is<ColorChangeOperator> ()) {
		const auto* cc = op->as<ColorChangeOperator> ();
		state.reference = cc->startValue->value->getVec3 ();
		state.hasColor = true;
		break;
	    }
	}
    }

    state.target = m_particle.instanceOverride.colorn->value->getVec3 ();
    state.applied = m_particle.instanceOverride.colornSet && (m_particle.flags & 8) == 0
	&& glm::any (glm::greaterThanEqual (glm::abs (state.target - state.reference), glm::vec3 (0.0035294117f)))
	&& colorOverrideReaches ();
    state.multiplied = state.applied && (!state.hasColor || getScene ().getScene ().version < 5);
    return state;
}

// WE's FUN_1402060d0 and FUN_1402098f0 (2.9.23): an override colour that does nothing on the object's own system (it
// equals the preset's reference colour, or flag 8) is switched off on every child too. Event children take the answer
// from the system that spawned them. 3232289987's white override on a colourless spawner leaves its letters green
bool CParticle::colorOverrideReaches () const {
    const CParticle* top = this;
    while (top->m_staticParent != nullptr) {
	top = top->m_staticParent;
    }
    if (top->m_follow != nullptr) {
	return top->m_follow->passesColorOverride ();
    }
    if (top->m_eventParent != nullptr) {
	return top->m_eventParent->passesColorOverride ();
    }
    return top == this || top->resolveColorOverride ().applied;
}

bool CParticle::passesColorOverride () const {
    if (m_follow != nullptr || m_eventParent != nullptr) {
	return colorOverrideReaches ();
    }
    return resolveColorOverride ().applied;
}

// WE's FUN_1401e71b0 (2.9.23): in HDR mode the colour a particle starts with is the override's brightness, times the
// override colour where that multiplies. Preset flag 8 (no colour override) switches the brightness off too
glm::vec3 CParticle::spawnColor () const {
    const ColorOverrideState ovr = resolveColorOverride ();
    const float brightness = getScene ().getScene ().hdr && (m_particle.flags & 8) == 0
	? m_particle.instanceOverride.brightness->value->getFloat ()
	: 1.0f;
    return (ovr.multiplied ? ovr.target : glm::vec3 (1.0f)) * brightness;
}

InitializerFunc CParticle::createColorRandomInitializer (const ColorRandomInitializer& init) {
    DynamicValue* minValue = init.min->value.get ();
    DynamicValue* maxValue = init.max->value.get ();

    return [this, minValue, maxValue] (ParticleInstance& p) {
	glm::vec3 lo = minValue->getVec3 (), hi = maxValue->getVec3 ();
	const ColorOverrideState ovr = resolveColorOverride ();
	if (ovr.applied) {
	    const glm::vec3 fromHsv = rgbToHsv (ovr.reference), toHsv = rgbToHsv (ovr.target);
	    lo = shiftColour (lo, fromHsv, toHsv);
	    hi = shiftColour (hi, fromHsv, toHsv);
	}
	p.color *= glm::mix (lo, hi, WallpaperEngine::Maths::randomFloat (m_rng, 0.0f, 1.0f));
	p.initial.color = p.color;
    };
}

InitializerFunc CParticle::createHSVColorRandomInitializer (const HSVColorRandomInitializer& init) {
    DynamicValue* hueMinValue = init.hueMin->value.get ();
    DynamicValue* hueMaxValue = init.hueMax->value.get ();
    DynamicValue* hueStepsValue = init.hueSteps->value.get ();
    DynamicValue* saturationMinValue = init.saturationMin->value.get ();
    DynamicValue* saturationMaxValue = init.saturationMax->value.get ();
    DynamicValue* valueMinValue = init.valueMin->value.get ();
    DynamicValue* valueMaxValue = init.valueMax->value.get ();

    return [this, hueMinValue, hueMaxValue, hueStepsValue, saturationMinValue, saturationMaxValue, valueMinValue,
	    valueMaxValue] (ParticleInstance& p) {
	float hueMin = hueMinValue->getFloat ();
	const float hueMax = hueMaxValue->getFloat ();
	const int steps = std::max (0, static_cast<int> (hueStepsValue->getFloat ()));
	float hueStep = 0.0f;
	float hueSpan = 0.0f;
	if (steps > 1) {
	    hueSpan = (hueMax - hueMin != 0.0f) ? (hueMax - hueMin) : 1.0f;
	    float denom = static_cast<float> (steps) - 1.0f;
	    if (std::abs (std::fmod (hueSpan, 1.0f)) < 0.0027777778f) {
		denom += 1.0f;
	    }
	    hueStep = hueSpan / denom;
	}

	float sMin = saturationMinValue->getFloat ();
	float sDelta = saturationMaxValue->getFloat () - sMin;
	float vMin = valueMinValue->getFloat ();
	float vDelta = valueMaxValue->getFloat () - vMin;

	const ColorOverrideState ovr = resolveColorOverride ();
	if (ovr.applied) {
	    const glm::vec3 toHsv = rgbToHsv (ovr.target);
	    sMin = glm::clamp ((toHsv.y - (sDelta * 0.5f + sMin)) + sMin, 0.0f, 1.0f);
	    if (sMin + sDelta > 1.0f) {
		sDelta = 1.0f - sMin;
	    }
	    vMin = glm::clamp ((toHsv.z - (vDelta * 0.5f + vMin)) + vMin, 0.0f, 1.0f);
	    if (vMin + vDelta > 1.0f) {
		vDelta = 1.0f - vMin;
	    }
	    hueMin = (toHsv.x - (hueSpan * 0.5f + hueMin)) + hueMin;
	}

	const int stepIndex = (steps > 0) ? std::uniform_int_distribution<int> (0, steps) (m_rng) : 0;
	const float h = static_cast<float> (stepIndex) * hueStep + hueMin;
	const float s = WallpaperEngine::Maths::randomFloat (m_rng, 0.0f, 1.0f) * sDelta + sMin;
	const float v = WallpaperEngine::Maths::randomFloat (m_rng, 0.0f, 1.0f) * vDelta + vMin;
	p.color *= hsvToRgb ({ h, s, v });
	p.initial.color = p.color;
    };
}

InitializerFunc CParticle::createSizeRandomInitializer (const SizeRandomInitializer& init) {
    DynamicValue* minValue = init.min->value.get ();
    DynamicValue* maxValue = init.max->value.get ();
    DynamicValue* exponentValue = init.exponent->value.get ();
    DynamicValue* sizeOverride = m_particle.instanceOverride.size->value.get ();

    return [this, minValue, maxValue, exponentValue, sizeOverride] (ParticleInstance& p) {
	float t = WallpaperEngine::Maths::randomFloat (m_rng, 0.0f, 1.0f);
	float exponent = exponentValue->getFloat ();
	float min = minValue->getFloat ();
	float max = maxValue->getFloat ();

	// Apply exponent for non-linear distribution
	float adjustedT = std::pow (t, exponent);
	p.size = (min + adjustedT * (max - min)) * sizeOverride->getFloat () / 2.0f;
	p.initial.size = p.size;
    };
}

InitializerFunc CParticle::createAlphaRandomInitializer (const AlphaRandomInitializer& init) {
    DynamicValue* minValue = init.min->value.get ();
    DynamicValue* maxValue = init.max->value.get ();
    DynamicValue* alphaOverride = m_particle.instanceOverride.alpha->value.get ();

    return [this, minValue, maxValue, alphaOverride] (ParticleInstance& p) {
	p.alpha = WallpaperEngine::Maths::randomFloat (m_rng, minValue->getFloat (), maxValue->getFloat ())
	    * alphaOverride->getFloat ();
	p.initial.alpha = p.alpha;
    };
}

InitializerFunc CParticle::createLifetimeRandomInitializer (const LifetimeRandomInitializer& init) {
    DynamicValue* minValue = init.min->value.get ();
    DynamicValue* maxValue = init.max->value.get ();
    DynamicValue* lifetimeOverride = m_particle.instanceOverride.lifetime->value.get ();

    return [this, minValue, maxValue, lifetimeOverride] (ParticleInstance& p) {
	p.lifetime = WallpaperEngine::Maths::randomFloat (m_rng, minValue->getFloat (), maxValue->getFloat ())
	    * lifetimeOverride->getFloat ();
	p.initial.lifetime = p.lifetime;
    };
}

InitializerFunc CParticle::createVelocityRandomInitializer (const VelocityRandomInitializer& init) {
    DynamicValue* minValue = init.min->value.get ();
    DynamicValue* maxValue = init.max->value.get ();
    DynamicValue* speedOverride = m_particle.instanceOverride.speed->value.get ();

    return [this, minValue, maxValue, speedOverride] (ParticleInstance& p) {
	glm::vec3 vel = WallpaperEngine::Maths::randomVec3 (m_rng, minValue->getVec3 (), maxValue->getVec3 ())
	    * speedOverride->getFloat ();
	vel.y = -vel.y;
	p.velocity += vel;
    };
}

InitializerFunc CParticle::createRotationRandomInitializer (const RotationRandomInitializer& init) {
    DynamicValue* minValue = init.min->value.get ();
    DynamicValue* maxValue = init.max->value.get ();
    DynamicValue* speedOverride = m_particle.instanceOverride.speed->value.get ();

    return [this, minValue, maxValue, speedOverride] (ParticleInstance& p) {
	// WE's instanceoverride speed scales velocities, not the start angle: 3233141951's light shafts
	// (rotationrandom -0.3..-0.4, speed 3.54) lay on their side when the angle was multiplied too.
	// WPE_ROT_SPEED=1 restores the old upstream rule for A/B checks.
	// WE 2.9.23 (0x1401dd9fc): a bare numeric JSON min/max sets rotation.z only (0, 0, v), whereas
	// DynamicValue::getVec3() broadcasts scalars to (v, v, v).
	auto asRotation = [] (const DynamicValue* v) {
	    const auto t = v->getType ();
	    if (t == DynamicValue::UnderlyingType::Float || t == DynamicValue::UnderlyingType::Int) {
		return glm::vec3 (0.0f, 0.0f, v->getFloat ());
	    }
	    return v->getVec3 ();
	};
	static const bool rotSpeed = getenv ("WPE_ROT_SPEED") != nullptr;
	p.rotation = WallpaperEngine::Maths::randomVec3 (m_rng, asRotation (minValue), asRotation (maxValue))
	    * (rotSpeed ? speedOverride->getFloat () : 1.0f);
    };
}

InitializerFunc CParticle::createAngularVelocityRandomInitializer (const AngularVelocityRandomInitializer& init) {
    DynamicValue* minValue = init.min->value.get ();
    DynamicValue* maxValue = init.max->value.get ();
    DynamicValue* exponentValue = init.exponent->value.get ();
    DynamicValue* speedOverride = m_particle.instanceOverride.speed->value.get ();

    return [this, minValue, maxValue, exponentValue, speedOverride] (ParticleInstance& p) {
	glm::vec3 minVec = minValue->getVec3 ();
	glm::vec3 maxVec = maxValue->getVec3 ();
	float exponent = exponentValue->getFloat ();

	// Apply exponent bias to random distribution
	// exponent = 1: uniform distribution
	// exponent -> 0: bias towards max
	// exponent >= 2: bias towards min
	glm::vec3 result;
	for (int i = 0; i < 3; i++) {
	    float t = WallpaperEngine::Maths::randomFloat (m_rng, 0.0f, 1.0f);
	    t = std::pow (t, exponent);
	    result[i] = minVec[i] + t * (maxVec[i] - minVec[i]);
	}

	p.angularVelocity = result * speedOverride->getFloat ();
    };
}

InitializerFunc CParticle::createTurbulentVelocityRandomInitializer (const TurbulentVelocityRandomInitializer& init) {
    DynamicValue* speedMin = init.speedMin->value.get ();
    DynamicValue* speedMax = init.speedMax->value.get ();
    DynamicValue* offsetVal = init.offset->value.get ();
    DynamicValue* scaleVal = init.scale->value.get ();
    DynamicValue* forwardVal = init.forward->value.get ();
    DynamicValue* timeScaleVal = init.timeScale->value.get ();
    DynamicValue* phaseMinVal = init.phaseMin->value.get ();
    DynamicValue* phaseMaxVal = init.phaseMax->value.get ();
    DynamicValue* rightVal = init.right->value.get ();
    DynamicValue* speedOverride = m_particle.instanceOverride.speed->value.get ();

    // WE 2.9.23 FUN_1402155d0 case 9: one slow 1D noise over the scene's clock turns "forward" round "right". The
    // particle's position plays no part, so everything born at one moment leaves the same way
    return [this, speedMin, speedMax, offsetVal, scaleVal, forwardVal, timeScaleVal, phaseMinVal, phaseMaxVal, rightVal,
	    speedOverride] (ParticleInstance& p) {
	// y up like WE, flipped at the end
	glm::vec3 forward = forwardVal->getVec3 ();
	glm::vec3 right = rightVal->getVec3 ();
	forward = glm::length (forward) > 0.0001f ? glm::normalize (forward) : glm::vec3 (0.0f, 1.0f, 0.0f);
	right = glm::length (right) > 0.0001f ? glm::normalize (right) : glm::vec3 (0.0f, 0.0f, 1.0f);

	const float speed = WallpaperEngine::Maths::randomFloat (m_rng, speedMin->getFloat (), speedMax->getFloat ());
	// WE binds turbulence-style "timescale" to instanceoverride rate (op 2, session 15)
	const float timeScale = timeScaleVal->getFloat () * m_particle.instanceOverride.rate->value->getFloat ();
	const float phase
	    = WallpaperEngine::Maths::randomFloat (m_rng, phaseMinVal->getFloat (), phaseMaxVal->getFloat ());

	const float angle = simplexNoise1 ((phase + static_cast<float> (g_SceneTime)) * timeScale) * glm::pi<float> () * scaleVal->getFloat ()
	    + offsetVal->getFloat ();
	glm::vec3 result = glm::mat3 (glm::rotate (glm::mat4 (1.0f), angle, right)) * forward;
	result.y = -result.y;

	// depth doesn't show on a 2D particle, and it pulls rope segments apart
	if ((m_particle.flags & 4) == 0) {
	    result.z = 0.0f;
	}

	p.velocity += result * speed * speedOverride->getFloat ();
    };
}

InitializerFunc
CParticle::createMapSequenceAroundControlPointInitializer (const MapSequenceAroundControlPointInitializer& init) {
    // WE FUN_14023b340 case 0xd: the particle keeps its distance from the control point and its place along the axis,
    // and is turned to the sequence's angle (0 = up, clockwise). The speed is added to what it had, in that frame
    DynamicValue* speedOverride = m_particle.instanceOverride.speed->value.get ();

    // the ring's frame, y up like WE (FUN_1401c19e0)
    const glm::vec3 axis = glm::length (init.axis) > 0.0f ? glm::normalize (init.axis) : glm::vec3 (0.0f, 0.0f, 1.0f);
    glm::vec3 right (1.0f, 0.0f, 0.0f);
    glm::vec3 up (0.0f, 1.0f, 0.0f);
    if (axis.x != 0.0f || axis.y != 0.0f) {
	right = glm::normalize (glm::vec3 (axis.y, -axis.x, 0.0f));
	up = glm::normalize (glm::cross (axis, right));
    }

    float step = 1.0f / std::max (init.count->value->getFloat (), 0.0001f);
    float sequence = 0.0f;

    return [this, &init, speedOverride, axis, right, up, step, sequence, restarts = 0u] (ParticleInstance& p) mutable {
	if (const uint32_t now = this->sequenceRestarts ((init.flags & 2) != 0); now != restarts) {
	    restarts = now;
	    sequence = 0.0f;
	}
	const glm::vec3 flip (1.0f, -1.0f, 1.0f);
	const int controlPoint = std::clamp (
	    static_cast<int> (init.controlPoint->value->getFloat ()), 0, static_cast<int> (m_controlPoints.size ()) - 1
	);
	const glm::vec3 center = controlPoint >= 0 ? m_controlPoints[controlPoint].position : glm::vec3 (0.0f);

	const glm::vec3 offset = (p.position - center) * flip;
	const float along = glm::dot (offset, axis);
	const float distance = glm::length (offset - axis * along);

	const float angle
	    = (init.bounds.x + sequence * (init.bounds.y - init.bounds.x)) * glm::two_pi<float> ();
	const glm::vec3 outward = up * std::cos (angle) + right * std::sin (angle);
	const glm::vec3 around = right * std::cos (angle) - up * std::sin (angle);

	const glm::vec3 speed = WallpaperEngine::Maths::randomVec3 (
				    m_rng, init.speedMin->value->getVec3 (), init.speedMax->value->getVec3 ()
				)
	    * speedOverride->getFloat ();

	p.position = center + (outward * distance + axis * along) * flip;
	p.velocity += (around * speed.x + outward * speed.y + axis * speed.z) * flip;

	sequence += step;
	if (sequence > 1.0f) {
	    if (init.mirror) {
		step = -step;
		sequence = 2.0f - sequence;
	    } else {
		sequence = std::fmod (sequence, 1.0f);
	    }
	} else if (sequence < 0.0f) {
	    step = -step;
	    sequence = -sequence;
	}
    };
}

InitializerFunc CParticle::createMapSequenceBetweenControlPointsInitializer (
    const MapSequenceBetweenControlPointsInitializer& init
) {
    // WE FUN_14023b340 case 0xe. "bounds" is kept as start and length, and the step walks 0..1 over count particles
    const glm::vec3 arcDirection = init.arcDirection * glm::vec3 (1.0f, -1.0f, 1.0f);
    float step = 1.0f / std::max (init.count - 1.0f, 0.0001f);
    float sequence = 0.0f;

    return [this, &init, arcDirection, step, sequence, restarts = 0u] (ParticleInstance& p) mutable {
	if (const uint32_t now = this->sequenceRestarts ((init.flags & 0x20) != 0); now != restarts) {
	    restarts = now;
	    sequence = 0.0f;
	}
	const glm::vec3 start = m_controlPoints[init.controlPointStart].position;
	glm::vec3 direction = m_controlPoints[init.controlPointEnd].position - start;
	const float length = std::max (glm::length (direction), std::numeric_limits<float>::min ());
	direction /= length;

	// the emitter's offset across the line survives, the part along it is replaced
	glm::vec3 across = p.position;
	if (isWorldSpace ()) {
	    across -= start;
	}
	across -= direction * glm::dot (across, direction);

	const float along = init.bounds.x + sequence * (init.bounds.y - init.bounds.x);
	// 1 in the middle of the line, 0 at both ends
	const float middle = 1.0f - std::pow (std::abs (sequence * 2.0f - 1.0f), 2.0f);

	if ((init.flags & 1) != 0) {
	    across *= middle;
	}
	p.position = start + across + direction * along * length;
	if ((init.flags & 8) != 0) {
	    p.position += arcDirection * middle * length * init.arcAmount;
	}
	if ((init.flags & 2) != 0) {
	    p.velocity *= middle;
	}
	if ((init.flags & 4) != 0) {
	    p.size *= 1.0f - init.sizeReductionAmount + init.sizeReductionAmount * middle;
	    p.initial.size = p.size;
	}

	sequence += step;
	if (sequence > 1.0f) {
	    if (init.mirror) {
		step = -step;
		sequence = 2.0f - sequence;
	    } else {
		sequence = 0.0f;
	    }
	} else if (sequence < 0.0f) {
	    step = -step;
	    sequence = -sequence;
	}
    };
}

// ========== OPERATORS ==========

void CParticle::setupOperators () {
    for (const auto& op : m_particle.operators) {
	if (!op) {
	    continue;
	}

	OperatorFunc func;

	if (op->is<MovementOperator> ()) {
	    func = createMovementOperator (*op->as<MovementOperator> ());
	} else if (op->is<AngularMovementOperator> ()) {
	    func = createAngularMovementOperator (*op->as<AngularMovementOperator> ());
	} else if (op->is<AlphaFadeOperator> ()) {
	    func = createAlphaFadeOperator (*op->as<AlphaFadeOperator> ());
	} else if (op->is<SizeChangeOperator> ()) {
	    func = createSizeChangeOperator (*op->as<SizeChangeOperator> ());
	} else if (op->is<AlphaChangeOperator> ()) {
	    func = createAlphaChangeOperator (*op->as<AlphaChangeOperator> ());
	} else if (op->is<ColorChangeOperator> ()) {
	    func = createColorChangeOperator (*op->as<ColorChangeOperator> ());
	} else if (op->is<TurbulenceOperator> ()) {
	    func = createTurbulenceOperator (*op->as<TurbulenceOperator> ());
	} else if (op->is<VortexOperator> ()) {
	    func = createVortexOperator (*op->as<VortexOperator> ());
	} else if (op->is<ControlPointAttractOperator> ()) {
	    func = createControlPointAttractOperator (*op->as<ControlPointAttractOperator> ());
	} else if (op->is<OscillateAlphaOperator> ()) {
	    func = createOscillateAlphaOperator (*op->as<OscillateAlphaOperator> ());
	} else if (op->is<OscillateSizeOperator> ()) {
	    func = createOscillateSizeOperator (*op->as<OscillateSizeOperator> ());
	} else if (op->is<OscillatePositionOperator> ()) {
	    func = createOscillatePositionOperator (*op->as<OscillatePositionOperator> ());
	} else {
	    sLog.out ("Unknown operator type");
	}

	if (func) {
	    m_operators.push_back (std::move (func));
	}
    }
}

OperatorFunc CParticle::createMovementOperator (const MovementOperator& op) {
    DynamicValue* dragValue = op.drag->value.get ();
    DynamicValue* gravityValue = op.gravity->value.get ();
    DynamicValue* speedOverride = m_particle.instanceOverride.speed->value.get ();

    return [this, dragValue, gravityValue, speedOverride] (
	       std::vector<ParticleInstance>& particles, uint32_t count, const std::vector<ControlPointData>&, float,
	       float dt
	   ) {
	float speed = speedOverride->getFloat ();
	float drag = dragValue->getFloat ();
	glm::vec3 gravity = gravityValue->getVec3 ();
	// Flip gravity Y for centered space
	gravity.y = -gravity.y;
	// World-space systems (flags & 1): gravity is a scene-space vector whatever the object's angles and
	// scale (Frieren 3444010160); particles live in the object's space here, so un-transform it. Every
	// other system turns and scales it with the object. Measured in WE: gravity (200,0) under -2.0 rad,
	// scale (2,1) accelerates (200,0) with flags 1 and (-166,-364) with flags 0.
	// WPE_GRAVITY_SCREEN=1 restores the old rule (scene-space for all).
	static const bool screenForAll = getenv ("WPE_GRAVITY_SCREEN") != nullptr;
	if (isWorldSpace () || screenForAll) {
	    gravity = glm::mat3 (m_modelMatrixInverse) * gravity;
	}

	const float decay = dragFactor (drag, dt);

	for (uint32_t i = 0; i < count; i++) {
	    auto& p = particles[i];
	    if (!p.alive) {
		continue;
	    }

	    // Update position FIRST using current velocity
	    // Velocity is already scaled by speed override
	    p.position += p.velocity * dt;

	    // Then apply forces to modify velocity for NEXT frame
	    // Apply gravity
	    p.velocity += gravity * dt * speed;

	    // Apply drag (velocity decay)
	    p.velocity *= decay;
	}
    };
}

OperatorFunc CParticle::createAngularMovementOperator (const AngularMovementOperator& op) {
    DynamicValue* dragValue = op.drag->value.get ();
    DynamicValue* forceValue = op.force->value.get ();
    DynamicValue* speedOverride = m_particle.instanceOverride.speed->value.get ();

    return [dragValue, forceValue, speedOverride] (
	       std::vector<ParticleInstance>& particles, uint32_t count, const std::vector<ControlPointData>&, float,
	       float dt
	   ) {
	float drag = dragValue->getFloat ();
	float speed = speedOverride->getFloat ();
	glm::vec3 force = forceValue->getVec3 ();
	const float decay = dragFactor (drag, dt);

	for (uint32_t i = 0; i < count; i++) {
	    auto& p = particles[i];
	    if (!p.alive) {
		continue;
	    }

	    // Update rotation using current angular velocity
	    p.rotation += p.angularVelocity * dt * speed;

	    // Apply force (angular acceleration)
	    p.angularVelocity += force * dt * speed;

	    // Apply drag (angular velocity decay)
	    // Positive drag slows down, negative drag speeds up
	    p.angularVelocity *= decay;

	    // Wrap rotation to prevent floating-point precision issues
	    const float pi = glm::pi<float> ();
	    const float two_pi = glm::two_pi<float> ();
	    for (int j = 0; j < 3; j++) {
		while (p.rotation[j] > pi) {
		    p.rotation[j] -= two_pi;
		}
		while (p.rotation[j] < -pi) {
		    p.rotation[j] += two_pi;
		}
	    }
	}
    };
}

OperatorFunc CParticle::createAlphaFadeOperator (const AlphaFadeOperator& op) {
    DynamicValue* fadeInTimeValue = op.fadeInTime->value.get ();
    DynamicValue* fadeOutTimeValue = op.fadeOutTime->value.get ();

    return
	[fadeInTimeValue, fadeOutTimeValue] (
	    std::vector<ParticleInstance>& particles, uint32_t count, const std::vector<ControlPointData>&, float, float
	) {
	    float fadeInTime = fadeInTimeValue->getFloat ();
	    float fadeOutTime = fadeOutTimeValue->getFloat ();

	    for (uint32_t i = 0; i < count; i++) {
		auto& p = particles[i];
		if (!p.alive) {
		    continue;
		}

		float life = p.getLifetimePos ();

		if (life <= fadeInTime) {
		    p.alpha *= WallpaperEngine::Maths::fadeValue (life, 0.0f, fadeInTime, 0.0f, 1.0f);
		} else if (life > fadeOutTime) {
		    p.alpha *= 1.0f - WallpaperEngine::Maths::fadeValue (life, fadeOutTime, 1.0f, 0.0f, 1.0f);
		}
	    }
	};
}

OperatorFunc CParticle::createSizeChangeOperator (const SizeChangeOperator& op) {
    DynamicValue* startTimeValue = op.startTime->value.get ();
    DynamicValue* endTimeValue = op.endTime->value.get ();
    DynamicValue* startValueValue = op.startValue->value.get ();
    DynamicValue* endValueValue = op.endValue->value.get ();
    // WE binds the instanceoverride "size" to sizechange's start/end values too (start*size, (end-start)*size;
    // q-pparse.c:9719), on top of sizerandom, unless the preset's top-level flags have 0x80. So an override
    // size s scales an aging particle by s^2 overall (1851524277's smoke1 clouds, size 1.8).
    DynamicValue* sizeOverride =
	(m_particle.flags & 0x80) == 0 ? m_particle.instanceOverride.size->value.get () : nullptr;

    return
	[startTimeValue, endTimeValue, startValueValue, endValueValue, sizeOverride] (
	    std::vector<ParticleInstance>& particles, uint32_t count, const std::vector<ControlPointData>&, float, float
	) {
	    float startTime = startTimeValue->getFloat ();
	    float endTime = endTimeValue->getFloat ();
	    float startValue = startValueValue->getFloat ();
	    float endValue = endValueValue->getFloat ();

	    for (uint32_t i = 0; i < count; i++) {
		auto& p = particles[i];
		if (!p.alive) {
		    continue;
		}

		float life = p.getLifetimePos ();
		float multiplier = WallpaperEngine::Maths::fadeValue (life, startTime, endTime, startValue, endValue);
		if (sizeOverride != nullptr) {
		    multiplier *= sizeOverride->getFloat ();
		}
		p.size = p.initial.size * multiplier;

		// Update oscillator base so oscillateSize combines properly
		p.oscillateSize.base = p.size;
	    }
	};
}

OperatorFunc CParticle::createAlphaChangeOperator (const AlphaChangeOperator& op) {
    DynamicValue* startTimeValue = op.startTime->value.get ();
    DynamicValue* endTimeValue = op.endTime->value.get ();
    DynamicValue* startValueValue = op.startValue->value.get ();
    DynamicValue* endValueValue = op.endValue->value.get ();

    return
	[startTimeValue, endTimeValue, startValueValue, endValueValue] (
	    std::vector<ParticleInstance>& particles, uint32_t count, const std::vector<ControlPointData>&, float, float
	) {
	    float startTime = startTimeValue->getFloat ();
	    float endTime = endTimeValue->getFloat ();
	    float startValue = startValueValue->getFloat ();
	    float endValue = endValueValue->getFloat ();

	    for (uint32_t i = 0; i < count; i++) {
		auto& p = particles[i];
		if (!p.alive) {
		    continue;
		}

		float life = p.getLifetimePos ();
		p.alpha *= WallpaperEngine::Maths::fadeValue (life, startTime, endTime, startValue, endValue);
	    }
	};
}

OperatorFunc CParticle::createColorChangeOperator (const ColorChangeOperator& op) {
    DynamicValue* startTimeValue = op.startTime->value.get ();
    DynamicValue* endTimeValue = op.endTime->value.get ();
    DynamicValue* startValueValue = op.startValue->value.get ();
    DynamicValue* endValueValue = op.endValue->value.get ();

    return
	[this, startTimeValue, endTimeValue, startValueValue, endValueValue] (
	    std::vector<ParticleInstance>& particles, uint32_t count, const std::vector<ControlPointData>&, float, float
	) {
	    float startTime = startTimeValue->getFloat ();
	    float endTime = endTimeValue->getFloat ();
	    glm::vec3 startValue = startValueValue->getVec3 ();
	    glm::vec3 endValue = endValueValue->getVec3 ();

	    const ColorOverrideState ovr = resolveColorOverride ();
	    if (ovr.applied) {
		const glm::vec3 fromHsv = rgbToHsv (ovr.reference), toHsv = rgbToHsv (ovr.target);
		startValue = shiftColour (startValue, fromHsv, toHsv);
		endValue = shiftColour (endValue, fromHsv, toHsv);
	    }

	    for (uint32_t i = 0; i < count; i++) {
		auto& p = particles[i];
		if (!p.alive) {
		    continue;
		}

		float life = p.getLifetimePos ();

		glm::vec3 color;
		color.r = WallpaperEngine::Maths::fadeValue (life, startTime, endTime, startValue.r, endValue.r);
		color.g = WallpaperEngine::Maths::fadeValue (life, startTime, endTime, startValue.g, endValue.g);
		color.b = WallpaperEngine::Maths::fadeValue (life, startTime, endTime, startValue.b, endValue.b);

		p.color = p.initial.color * color;
	    }
	};
}

OperatorFunc CParticle::createTurbulenceOperator (const TurbulenceOperator& op) {
    DynamicValue* scaleValue = op.scale->value.get ();
    DynamicValue* speedMinValue = op.speedMin->value.get ();
    DynamicValue* speedMaxValue = op.speedMax->value.get ();
    DynamicValue* timeScaleValue = op.timeScale->value.get ();
    DynamicValue* maskValue = op.mask->value.get ();
    DynamicValue* phaseMinValue = op.phaseMin->value.get ();
    DynamicValue* phaseMaxValue = op.phaseMax->value.get ();
    DynamicValue* speedOverride = m_particle.instanceOverride.speed->value.get ();
    // WE binds the operator "timescale" to instanceoverride rate (op 2, session 15)
    DynamicValue* rateOverride = m_particle.instanceOverride.rate->value.get ();

    // audioprocessingmode != 0 scales the push by the music level (same response as emitter rates, WE's shared
    // FUN_1401c1e20 parse at turbulence +0xd0): silence = no turbulence. 2276724486's background cows have
    // mode 3, speed 1000..10000: applied unscaled they were flung off screen at once.
    DynamicValue* audioModeValue = op.audioProcessingMode->value.get ();
    DynamicValue* audioBoundsValue = op.audioProcessingBounds->value.get ();
    DynamicValue* audioExponentValue = op.audioProcessingExponent->value.get ();
    DynamicValue* audioFreqStartValue = op.audioProcessingFrequencyStart->value.get ();
    DynamicValue* audioFreqEndValue = op.audioProcessingFrequencyEnd->value.get ();

    // Phase and speed are randomized once per operator instance, not per particle
    const float phase
	= WallpaperEngine::Maths::randomFloat (m_rng, phaseMinValue->getFloat (), phaseMaxValue->getFloat ());
    const float turbSpeed
	= WallpaperEngine::Maths::randomFloat (m_rng, speedMinValue->getFloat (), speedMaxValue->getFloat ());

    // World-space systems (flags & 1): WE keeps their particles in scene space, so the noise is sampled at the
    // scene position and the push is in scene units. The fork simulates them in object space (see the
    // emitters and gravity), so sample at m_modelMatrix * position and un-transform the push. Without it
    // 2734266359's fireworks2hit (flags 1, under fireworks2's scale 3.15 x 3.68) burst ~3x too wide.
    const bool world = isWorldSpace ();

    return [this, world, scaleValue, timeScaleValue, maskValue, speedOverride, rateOverride, phase, turbSpeed,
	    audioModeValue, audioBoundsValue, audioExponentValue, audioFreqStartValue, audioFreqEndValue] (
	       std::vector<ParticleInstance>& particles, uint32_t count, const std::vector<ControlPointData>&,
	       float currentTime, float dt
	   ) {
	const float noiseScale = scaleValue->getFloat () * 2.0f;
	const float timeScale = timeScaleValue->getFloat () * rateOverride->getFloat ();
	const glm::vec3 mask = maskValue->getVec3 ();
	const float speed = speedOverride->getFloat ()
	    * audioResponse (
			    getScene (), static_cast<int> (audioModeValue->getFloat ()), audioBoundsValue->getVec2 (),
			    audioExponentValue->getFloat (), static_cast<int> (audioFreqStartValue->getFloat ()),
			    static_cast<int> (audioFreqEndValue->getFloat ())
	    );
	if (speed == 0.0f) {
	    return;
	}

	if (turbSpeed <= 0.0001f) {
	    return;
	}

	for (size_t i = 0; i < count; ++i) {
	    ParticleInstance& p = particles[i];
	    if (!p.alive) {
		continue;
	    }

	    glm::vec3 noisePos = world ? glm::vec3 (m_modelMatrix * glm::vec4 (p.position, 1.0f)) : p.position;
	    noisePos.x += phase + timeScale * currentTime;
	    noisePos *= noiseScale;

	    glm::vec3 curlDir = curlNoise (noisePos);
	    const float len = glm::length (curlDir);
	    if (len > 0.0001f) {
		curlDir = (curlDir / len) * turbSpeed;
	    }

	    curlDir *= mask;
	    if (world) {
		curlDir = glm::mat3 (m_modelMatrixInverse) * curlDir;
	    }
	    p.velocity += curlDir * dt * speed;
	}
    };
}

OperatorFunc CParticle::createVortexOperator (const VortexOperator& op) {
    int controlPoint = op.controlPoint;
    int flags = op.flags;
    DynamicValue* axisValue = op.axis->value.get ();
    DynamicValue* offsetValue = op.offset->value.get ();
    DynamicValue* distanceInnerValue = op.distanceInner->value.get ();
    DynamicValue* distanceOuterValue = op.distanceOuter->value.get ();
    DynamicValue* speedInnerValue = op.speedInner->value.get ();
    DynamicValue* speedOuterValue = op.speedOuter->value.get ();
    DynamicValue* centerForceValue = op.centerForce->value.get ();
    DynamicValue* ringRadiusValue = op.ringRadius->value.get ();
    DynamicValue* ringWidthValue = op.ringWidth->value.get ();
    DynamicValue* ringPullDistanceValue = op.ringPullDistance->value.get ();
    DynamicValue* ringPullForceValue = op.ringPullForce->value.get ();
    DynamicValue* audioModeValue = op.audioProcessingMode->value.get ();
    DynamicValue* speedOverride = m_particle.instanceOverride.speed->value.get ();

    // Check if audio processing is enabled
    int audioMode = static_cast<int> (audioModeValue->getFloat ());

    // Extract flag bits
    bool infiniteAxis = (flags & 1) != 0;
    bool maintainDistance = (flags & 2) != 0;
    bool ringShape = (flags & 4) != 0;

    return [controlPoint, axisValue, offsetValue, distanceInnerValue, distanceOuterValue, speedInnerValue,
	    speedOuterValue, centerForceValue, ringRadiusValue, ringWidthValue, ringPullDistanceValue,
	    ringPullForceValue, audioMode, infiniteAxis, maintainDistance, ringShape, speedOverride] (
	       std::vector<ParticleInstance>& particles, uint32_t count,
	       const std::vector<ControlPointData>& controlPoints, float, float dt
	   ) {
	// Audio modulation (when implemented, this will sample from audio context)
	float audioAmplitude = 0.0f; // TODO: Sample from AudioContext when audio processing is implemented

	// If audio mode is enabled but no audio, skip vortex entirely
	if (audioMode > 0 && audioAmplitude == 0.0f) {
	    return;
	}

	glm::vec3 axis = axisValue->getVec3 ();
	glm::vec3 offset = offsetValue->getVec3 ();
	offset.y = -offset.y;
	float distanceInner = distanceInnerValue->getFloat ();
	float distanceOuter = distanceOuterValue->getFloat ();
	float speedInner = speedInnerValue->getFloat ();
	float speedOuter = speedOuterValue->getFloat ();
	float centerForce = centerForceValue->getFloat ();
	float ringRadius = ringRadiusValue->getFloat ();
	float ringWidth = ringWidthValue->getFloat ();
	float ringPullDistance = ringPullDistanceValue->getFloat ();
	float ringPullForce = ringPullForceValue->getFloat ();

	// Apply audio modulation to speeds
	if (audioMode > 0) {
	    speedInner *= (1.0f + audioAmplitude);
	    speedOuter *= (1.0f + audioAmplitude);
	}

	// Get vortex center from control point
	glm::vec3 center = glm::vec3 (0.0f);
	if (controlPoint >= 0 && controlPoint < static_cast<int> (controlPoints.size ())) {
	    center = controlPoints[controlPoint].position + offset;
	} else {
	    center = offset;
	}

	// Normalize axis
	if (glm::length (axis) > 0.0f) {
	    axis = glm::normalize (axis);
	} else {
	    axis = glm::vec3 (0.0f, 0.0f, 1.0f); // Default to Z-axis
	}

	for (uint32_t i = 0; i < count; i++) {
	    auto& p = particles[i];
	    if (!p.alive) {
		continue;
	    }

	    // Calculate vector from center to particle
	    glm::vec3 toParticle = p.position - center;

	    // For infinite axis mode, project onto plane perpendicular to axis (cylinder shape)
	    // Otherwise use full 3D distance (sphere shape)
	    float axialDistance = 0.0f;
	    glm::vec3 radialVector = toParticle;
	    if (infiniteAxis) {
		// Project out the axis component
		axialDistance = glm::dot (toParticle, axis);
		radialVector = toParticle - axis * axialDistance;
	    }

	    float distance = glm::length (radialVector);

	    // Compute tangent direction (perpendicular to both axis and radial vector)
	    glm::vec3 tangent = glm::cross (axis, radialVector);
	    if (glm::length (tangent) > 0.001f) {
		tangent = glm::normalize (tangent);
	    } else {
		continue; // Particle is on the axis
	    }

	    // Calculate spin speed and apply forces based on mode
	    float speed = 0.0f;
	    glm::vec3 radialForce = glm::vec3 (0.0f);

	    if (ringShape) {
		// Ring mode: hollow center with ring-shaped influence zone
		float ringInner = ringRadius - ringWidth * 0.5f;
		float ringOuter = ringRadius + ringWidth * 0.5f;

		if (distance < ringInner) {
		    // Inside the ring's hollow center - no spin, but may be pulled outward
		    speed = 0.0f;
		} else if (distance <= ringOuter) {
		    // Inside the ring - full effect
		    float t = (distance - ringInner) / ringWidth;
		    speed = glm::mix (speedInner, speedOuter, t);
		} else if (distance <= ringOuter + ringPullDistance) {
		    // Outside ring but within pull distance - attract toward ring
		    float pullT = (distance - ringOuter) / ringPullDistance;
		    speed = speedOuter * (1.0f - pullT);
		    // Pull toward ring
		    if (distance > 0.001f) {
			glm::vec3 towardRing = -glm::normalize (radialVector);
			radialForce = towardRing * ringPullForce * pullT;
		    }
		} else {
		    // Too far from ring - no effect
		    speed = 0.0f;
		}
	    } else {
		// Standard vortex mode
		float disMid = distanceOuter - distanceInner + 0.1f;

		if (disMid < 0 || distance < distanceInner) {
		    speed = speedInner;
		} else if (distance > distanceOuter) {
		    speed = speedOuter;
		} else {
		    float t = (distance - distanceInner) / disMid;
		    speed = glm::mix (speedInner, speedOuter, t);
		}
	    }

	    // Apply tangential velocity (spinning)
	    p.velocity += tangent * speed * dt * speedOverride->getFloat ();

	    // Apply radial force (ring pull)
	    p.velocity += radialForce * dt * speedOverride->getFloat ();

	    // Apply center force when maintain distance is enabled
	    if (maintainDistance && distance > 0.001f) {
		glm::vec3 towardCenter = -glm::normalize (radialVector);
		p.velocity += towardCenter * centerForce * dt * speedOverride->getFloat ();
	    }
	}
    };
}

OperatorFunc CParticle::createControlPointAttractOperator (const ControlPointAttractOperator& op) {
    int controlPoint = op.controlPoint;
    DynamicValue* originValue = op.origin->value.get ();
    DynamicValue* scaleValue = op.scale->value.get ();
    DynamicValue* thresholdValue = op.threshold->value.get ();
    DynamicValue* speedOverride = m_particle.instanceOverride.speed->value.get ();

    return [controlPoint, originValue, scaleValue, thresholdValue, speedOverride] (
	       std::vector<ParticleInstance>& particles, uint32_t count,
	       const std::vector<ControlPointData>& controlPoints, float currentTime, float dt
	   ) {
	// Get dynamic values
	glm::vec3 origin = originValue->getVec3 ();
	float scale = scaleValue->getFloat ();
	float threshold = thresholdValue->getFloat () / 2.0f;

	// Get control point position
	if (controlPoint < 0 || controlPoint >= static_cast<int> (controlPoints.size ())) {
	    return;
	}

	origin.y = -origin.y;
	glm::vec3 center = controlPoints[controlPoint].position + origin;

	// Apply attraction force to all particles within threshold
	for (uint32_t i = 0; i < count; i++) {
	    auto& p = particles[i];
	    if (!p.alive) {
		continue;
	    }

	    // Calculate distance and direction to control point
	    glm::vec3 toCenter = center - p.position;
	    float distance = glm::length (toCenter);

	    // Only apply force if within threshold
	    if (distance > 0.001f && distance < threshold) {
		// Normalize direction
		glm::vec3 direction = toCenter / distance;

		// Apply constant force in direction of control point
		glm::vec3 forceVec = direction * scale * dt;
		p.velocity += forceVec * speedOverride->getFloat ();
	    }
	}
    };
}

OperatorFunc CParticle::createOscillateAlphaOperator (const OscillateAlphaOperator& op) {
    DynamicValue* freqMinValue = op.frequencyMin->value.get ();
    DynamicValue* freqMaxValue = op.frequencyMax->value.get ();
    DynamicValue* scaleMinValue = op.scaleMin->value.get ();
    DynamicValue* scaleMaxValue = op.scaleMax->value.get ();
    DynamicValue* phaseMinValue = op.phaseMin->value.get ();
    DynamicValue* phaseMaxValue = op.phaseMax->value.get ();

    return
	[this, freqMinValue, freqMaxValue, scaleMinValue, scaleMaxValue, phaseMinValue, phaseMaxValue] (
	    std::vector<ParticleInstance>& particles, uint32_t count, const std::vector<ControlPointData>&, float, float
	) {
	    float freqMin = freqMinValue->getFloat ();
	    float freqMax = freqMaxValue->getFloat ();
	    float scaleMin = scaleMinValue->getFloat ();
	    float scaleMax = scaleMaxValue->getFloat ();
	    float phaseMin = phaseMinValue->getFloat ();
	    float phaseMax = phaseMaxValue->getFloat ();

	    for (uint32_t i = 0; i < count; i++) {
		auto& p = particles[i];

		// Initialize per-particle oscillator values on first use
		if (!p.oscillateAlpha.initialized) {
		    p.oscillateAlpha.frequency = WallpaperEngine::Maths::randomFloat (m_rng, freqMin, freqMax);
		    p.oscillateAlpha.scale = WallpaperEngine::Maths::randomFloat (m_rng, scaleMin, scaleMax);
		    p.oscillateAlpha.phase
			= WallpaperEngine::Maths::randomFloat (m_rng, phaseMin, phaseMax + 2.0f * glm::pi<float> ());
		    p.oscillateAlpha.initialized = true;
		}

		// Calculate oscillation: interpolate between scaleMin and scaleMax using cosine wave
		float w = p.oscillateAlpha.frequency;
		float t = p.age;
		float cosVal = (std::cos (w * t + p.oscillateAlpha.phase) + 1.0f) * 0.5f;
		float multiplier = glm::mix (scaleMin, scaleMax, cosVal);

		p.alpha *= multiplier;
	    }
	};
}

OperatorFunc CParticle::createOscillateSizeOperator (const OscillateSizeOperator& op) {
    DynamicValue* freqMinValue = op.frequencyMin->value.get ();
    DynamicValue* freqMaxValue = op.frequencyMax->value.get ();
    DynamicValue* scaleMinValue = op.scaleMin->value.get ();
    DynamicValue* scaleMaxValue = op.scaleMax->value.get ();
    DynamicValue* phaseMinValue = op.phaseMin->value.get ();
    DynamicValue* phaseMaxValue = op.phaseMax->value.get ();

    return
	[this, freqMinValue, freqMaxValue, scaleMinValue, scaleMaxValue, phaseMinValue, phaseMaxValue] (
	    std::vector<ParticleInstance>& particles, uint32_t count, const std::vector<ControlPointData>&, float, float
	) {
	    float freqMin = freqMinValue->getFloat ();
	    float freqMax = freqMaxValue->getFloat ();
	    float scaleMin = scaleMinValue->getFloat ();
	    float scaleMax = scaleMaxValue->getFloat ();
	    float phaseMin = phaseMinValue->getFloat ();
	    float phaseMax = phaseMaxValue->getFloat ();

	    for (uint32_t i = 0; i < count; i++) {
		auto& p = particles[i];

		// Initialize per-particle oscillator values on first use
		if (!p.oscillateSize.initialized) {
		    p.oscillateSize.frequency = WallpaperEngine::Maths::randomFloat (m_rng, freqMin, freqMax);
		    p.oscillateSize.scale = WallpaperEngine::Maths::randomFloat (m_rng, scaleMin, scaleMax);
		    p.oscillateSize.phase
			= WallpaperEngine::Maths::randomFloat (m_rng, phaseMin, phaseMax + 2.0f * glm::pi<float> ());
		    p.oscillateSize.base = p.size; // Capture initial base
		    p.oscillateSize.initialized = true;
		}

		// Calculate oscillation: interpolate between scaleMin and scaleMax using cosine wave
		float w = p.oscillateSize.frequency;
		float t = p.age;
		float cosVal = (std::cos (w * t + p.oscillateSize.phase) + 1.0f) * 0.5f;
		float multiplier = glm::mix (scaleMin, scaleMax, cosVal);

		// Apply to base value (sizeChange updates base each frame if present)
		p.size = p.oscillateSize.base * multiplier;
	    }
	};
}

OperatorFunc CParticle::createOscillatePositionOperator (const OscillatePositionOperator& op) {
    DynamicValue* freqMinValue = op.frequencyMin->value.get ();
    DynamicValue* freqMaxValue = op.frequencyMax->value.get ();
    DynamicValue* scaleMinValue = op.scaleMin->value.get ();
    DynamicValue* scaleMaxValue = op.scaleMax->value.get ();
    DynamicValue* phaseMinValue = op.phaseMin->value.get ();
    DynamicValue* phaseMaxValue = op.phaseMax->value.get ();
    DynamicValue* maskValue = op.mask->value.get ();
    DynamicValue* speedOverride = m_particle.instanceOverride.speed->value.get ();

    return [this, freqMinValue, freqMaxValue, scaleMinValue, scaleMaxValue, phaseMinValue, phaseMaxValue, maskValue,
	    speedOverride] (
	       std::vector<ParticleInstance>& particles, uint32_t count, const std::vector<ControlPointData>&, float,
	       float dt
	   ) {
	float freqMin = freqMinValue->getFloat ();
	float freqMax = freqMaxValue->getFloat ();
	float scaleMin = scaleMinValue->getFloat ();
	float scaleMax = scaleMaxValue->getFloat ();
	float phaseMin = phaseMinValue->getFloat ();
	float phaseMax = phaseMaxValue->getFloat ();
	glm::vec3 mask = maskValue->getVec3 ();

	for (uint32_t i = 0; i < count; i++) {
	    auto& p = particles[i];

	    // Initialize per-particle oscillator values on first use (per axis)
	    if (!p.oscillatePosition.initialized) {
		for (int axis = 0; axis < 3; axis++) {
		    p.oscillatePosition.frequency[axis] = WallpaperEngine::Maths::randomFloat (m_rng, freqMin, freqMax);
		    p.oscillatePosition.scale[axis] = WallpaperEngine::Maths::randomFloat (m_rng, scaleMin, scaleMax);
		    p.oscillatePosition.phase[axis]
			= WallpaperEngine::Maths::randomFloat (m_rng, phaseMin, phaseMax + 2.0f * glm::pi<float> ());
		}
		p.oscillatePosition.initialized = true;
	    }

	    // Calculate position delta for each axis
	    float t = p.age;
	    glm::vec3 delta (0.0f);

	    for (int axis = 0; axis < 3; axis++) {
		float w = 2.0f * glm::pi<float> () * p.oscillatePosition.frequency[axis] / (2.0f * glm::pi<float> ());
		// Derivative of cos is -sin, multiply by dt for position change
		float move
		    = -p.oscillatePosition.scale[axis] * w * std::sin (w * t + p.oscillatePosition.phase[axis]) * dt;
		// Apply mask as bias multiplier for this axis
		delta[axis] = move * mask[axis] * speedOverride->getFloat ();
	    }

	    p.position += delta;
	}
    };
}

// ========== RENDERING ==========

void CParticle::setupSpritesheetGeometry () {
    const auto texture = getTexture ();
    if (!texture || m_spritesheetFrames <= 0 || m_spritesheetCols <= 0 || m_spritesheetRows <= 0) {
	return;
    }
    // resolution: xy = GL texture, zw = the frame size for an animated (TEXS) texture, the image
    // size otherwise. 3460798524's katakana sheet is 9x8 cells of 50 px = 450x400 inside 512x512
    const glm::vec4 res = *texture->getResolution ();
    if (res.x <= 0.0f || res.y <= 0.0f) {
	return;
    }
    const glm::vec2 cols (static_cast<float> (m_spritesheetCols), static_cast<float> (m_spritesheetRows));
    m_spritesheetCell = texture->isAnimated () ? glm::vec2 (res.z, res.w) : glm::vec2 (res.z, res.w) / cols;
    // the TEXS header stores the frame size as integers; the frames themselves have the real one.
    // 2389298730's jellyfish1 is 6x6 cells of 170.67 px listed as 170: the picture slid up to 3.3 px
    // along each row and snapped back at every wrap, a jolt every 6 cells
    if (texture->isAnimated () && !texture->getFrames ().empty ()) {
	const auto& frame = *texture->getFrames ().front ();
	if (std::abs (frame.width1 - m_spritesheetCell.x) < 1.0f
	    && std::abs (frame.height1 - m_spritesheetCell.y) < 1.0f) {
	    m_spritesheetCell = glm::vec2 (frame.width1, frame.height1);
	}
    }
    m_spritesheetAtlas = m_spritesheetCell * cols;
    // the GL texture as uploaded: a PNG/JPEG-backed .tex is decoded to its image size (CTexture
    // uploads the mip as stbi gives it), so the header's padded size in res.xy is not what the
    // shader samples. 3373818743's bird sheet is a 1603x616 PNG in a "2048x1024" header and drew
    // chopped blocks with res.xy; CPass's sprite-animation UVs already use this size
    m_spritesheetTexture = glm::vec2 (texture->getTextureWidth (0), texture->getTextureHeight (0));
    if (m_spritesheetCell.x <= 0.0f || m_spritesheetCell.y <= 0.0f) {
	m_spritesheetCell = m_spritesheetAtlas = m_spritesheetTexture = glm::vec2 (0.0f);
    }
}

void CParticle::setupPass () {
    if (!m_particle.material || !m_particle.material->material || m_particle.material->material->passes.empty ()) {
	sLog.error ("No valid material for particle ", m_particle.name);
	return;
    }

    const auto& firstPass = **m_particle.material->material->passes.begin ();

    // Build override with particle-specific combos
    m_passOverride = std::make_unique<ImageEffectPassOverride> ();
    m_passOverride->combos["THICKFORMAT"] = 1;
    if (m_useRopeRenderer) {
	m_passOverride->shaderOverride = "genericropeparticle";
	// see ShaderUnit::preprocess; the flat camera's eye is a stand-in, so flat scenes keep the view direction
	const bool perspective = getScene ().getScene ().camera.projection.isPerspective || (m_particle.flags & 4) != 0;
	if (perspective && m_particle.renderers[0].orientation == ParticleRenderer::Orientation::Screen) {
	    m_passOverride->combos["ROPE_FROM_EYE"] = 1;
	}
    }
    if (m_spritesheetFrames > 0) {
	m_passOverride->combos["SPRITESHEET"] = 1;
	// WE's frame math (common_particles.h ComputeSpriteFrame) walks cells of g_RenderVar1.xy
	// texture-UV units and wraps rows at 1.0; when the sheet does not fill the padded texture's
	// width it needs this combo to wrap at the unpadded width instead
	if (m_spritesheetAtlas.x > 0.0f && std::abs (m_spritesheetAtlas.x - m_spritesheetTexture.x) > 0.5f) {
	    m_passOverride->combos["SPRITESHEETBLENDNPOT"] = 1;
	}
	// WE crossfades to the next cell (genericparticle.frag SPRITESHEETBLEND) unless the system
	// has flag 2 or uses randomframe (2.9.23 FUN_1401e7f20). Without it a slow sheet steps:
	// 2389298730's jellyfish run 23 cells/s, which juddered on 60 fps video
	if ((m_particle.flags & 2) == 0 && m_particle.animationMode != "randomframe") {
	    m_passOverride->combos["SPRITESHEETBLEND"] = 1;
	}
    }
    if (m_useTrailRenderer) {
	m_passOverride->combos["TRAILRENDERER"] = 1;
    }
    // WE sets this combo for the alphatocoverage blend mode; genericparticle's GLSL path then discards alpha < 0.5.
    // WE's 2026-12-11 shaders call it NATIVEBLENDPREP == 2; shaders shipped inside older scenes keep the old name
    if (firstPass.blending == BlendingMode_AlphaToCoverage) {
	m_passOverride->combos["ALPHATOCOVERAGE"] = 1;
	m_passOverride->combos["NATIVEBLENDPREP"] = 2;
    }

    // Force texture 0 to use the input (particle texture) rather than the shader's
    // default "util/white" annotation, which would override it in setupRenderTexture()
    m_passBinds = { { 0, "previous" } };

    // Check if material uses REFRACT combo
    auto refractIt = firstPass.combos.find ("REFRACT");
    m_hasRefract = refractIt != firstPass.combos.end () && refractIt->second != 0;

    // Create the FBO provider for CPass
    m_passFBOProvider = std::make_shared<FBOProvider> (this);

    // For REFRACT: create a copy FBO that shadows _rt_FullFrameBuffer.
    // The REFRACT shader reads g_Texture3 (= _rt_FullFrameBuffer) while we render TO the scene FBO.
    // Reading from the same FBO being rendered to is undefined behavior in OpenGL, causing
    // black reads on NVIDIA. By placing a copy FBO with the same name in our FBOProvider,
    // CPass resolves g_Texture3 to the copy instead. We blit the scene content before each render.
    if (m_hasRefract) {
	auto sceneFBO = getScene ().getFBO ();
	float w = static_cast<float> (sceneFBO->getRealWidth ());
	float h = static_cast<float> (sceneFBO->getRealHeight ());
	m_refractFBO = m_passFBOProvider->create (
	    "_rt_FullFrameBuffer", sceneFBO->getFormat (), TextureFlags_ClampUVs, 1.0f, { w, h }, { w, h }
	);
    }

    // Create CPass with the WP particle shader
    m_pass = new Effects::CPass (*this, m_passFBOProvider, firstPass, *m_passOverride, m_passBinds, std::nullopt);

    // Set destination to scene FBO and input to particle texture
    m_pass->setDestination (getScene ().getFBO ());
    // a material with no texture ("textures": [null], 3379996991's vapor0 rope) samples the shader
    // default util/white, as in WE; a null input made CPass skip the draw
    m_pass->setInput (getTexture () ?: getScene ().getContext ().resolveTexture ("util/white"));

    // Set matrix pointers - CPass will dereference these each frame
    m_pass->setModelViewProjectionMatrix (&m_drawMvpMatrix);
    m_pass->setModelViewProjectionMatrixInverse (&m_drawMvpMatrixInverse);
    m_pass->setModelMatrix (&m_drawModelMatrix);
    m_pass->setViewProjectionMatrix (&m_viewProjectionMatrix);

    // Create OpenGL buffers
    GLint prevVAO = 0;
    glGetIntegerv (GL_VERTEX_ARRAY_BINDING, &prevVAO);

    glGenVertexArrays (1, &m_vao);
    glGenBuffers (1, &m_vbo);
    glGenBuffers (1, &m_ebo);

    glBindVertexArray (m_vao);
    glBindBuffer (GL_ARRAY_BUFFER, m_vbo);
    glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, m_ebo);

    const GLuint program = m_pass->getProgramID ();

    if (m_useRopeRenderer) {
	// Rope vertex layout: 7 attributes, 26 floats/vertex, stride=104 bytes
	// a_PositionVec4(4) + a_TexCoordVec4(4) + a_TexCoordVec4C1(4) + a_TexCoordVec4C2(4)
	// + a_TexCoordVec4C3(4) + a_TexCoordC4(2) + a_Color(4) = 26
	const GLsizei stride = sizeof (float) * ROPE_FLOATS_PER_VERTEX;

	const GLint loc0 = glGetAttribLocation (program, "a_PositionVec4");
	const GLint loc1 = glGetAttribLocation (program, "a_TexCoordVec4");
	const GLint loc2 = glGetAttribLocation (program, "a_TexCoordVec4C1");
	const GLint loc3 = glGetAttribLocation (program, "a_TexCoordVec4C2");
	const GLint loc4 = glGetAttribLocation (program, "a_TexCoordVec4C3");
	const GLint loc5 = glGetAttribLocation (program, "a_TexCoordC4");
	const GLint loc6 = glGetAttribLocation (program, "a_Color");

	if (loc0 >= 0) {
	    glEnableVertexAttribArray (loc0);
	    glVertexAttribPointer (loc0, 4, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 0));
	}
	if (loc1 >= 0) {
	    glEnableVertexAttribArray (loc1);
	    glVertexAttribPointer (loc1, 4, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 4));
	}
	if (loc2 >= 0) {
	    glEnableVertexAttribArray (loc2);
	    glVertexAttribPointer (loc2, 4, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 8));
	}
	if (loc3 >= 0) {
	    glEnableVertexAttribArray (loc3);
	    glVertexAttribPointer (loc3, 4, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 12));
	}
	if (loc4 >= 0) {
	    glEnableVertexAttribArray (loc4);
	    glVertexAttribPointer (loc4, 4, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 16));
	}
	if (loc5 >= 0) {
	    glEnableVertexAttribArray (loc5);
	    glVertexAttribPointer (loc5, 2, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 20));
	}
	if (loc6 >= 0) {
	    glEnableVertexAttribArray (loc6);
	    glVertexAttribPointer (loc6, 4, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 22));
	}
    } else {
	bindSpriteAttributes (program);
    }

    glBindVertexArray (prevVAO);

    setupGeometryCallbacks (*m_pass, m_vao);
    setupParticleUniforms (*m_pass, m_renderVar0, m_orientationUp, m_orientationRight, m_orientationForward);
    setupExtraPasses (firstPass);
}

void CParticle::bindSpriteAttributes (GLuint program) {
    // Sprite vertex layout: 5 attributes, 17 floats/vertex, stride=68 bytes
    // a_Position(3) + a_TexCoordVec4(4) + a_Color(4) + a_TexCoordVec4C1(4) + a_TexCoordC2(2) = 17
    const GLsizei stride = sizeof (float) * SPRITE_FLOATS_PER_VERTEX;

    const GLint loc0 = glGetAttribLocation (program, "a_Position");
    const GLint loc1 = glGetAttribLocation (program, "a_TexCoordVec4");
    const GLint loc2 = glGetAttribLocation (program, "a_Color");
    const GLint loc3 = glGetAttribLocation (program, "a_TexCoordVec4C1");
    const GLint loc4 = glGetAttribLocation (program, "a_TexCoordC2");

    if (loc0 >= 0) {
	glEnableVertexAttribArray (loc0);
	glVertexAttribPointer (loc0, 3, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 0));
    }
    if (loc1 >= 0) {
	glEnableVertexAttribArray (loc1);
	glVertexAttribPointer (loc1, 4, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 3));
    }
    if (loc2 >= 0) {
	glEnableVertexAttribArray (loc2);
	glVertexAttribPointer (loc2, 4, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 7));
    }
    if (loc3 >= 0) {
	glEnableVertexAttribArray (loc3);
	glVertexAttribPointer (loc3, 4, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 11));
    }
    if (loc4 >= 0) {
	glEnableVertexAttribArray (loc4);
	glVertexAttribPointer (loc4, 2, GL_FLOAT, GL_FALSE, stride, (void*)(sizeof (float) * 15));
    }
}

void CParticle::setupExtraPasses (const MaterialPass& firstPass) {
    // A system can list several renderers and WE draws each of them: 3465215190's snow is "sprite" plus
    // "spritetrail", a dot with a streak through it. Both take the same quads, only TRAILRENDERER differs
    for (size_t i = 1; i < m_particle.renderers.size (); i++) {
	const auto& renderer = m_particle.renderers[i];
	if (m_useRopeRenderer || (renderer.name != "sprite" && renderer.name != "spritetrail")) {
	    sLog.error ("Particle ", m_particle.name, ": extra renderer not drawn: ", renderer.name);
	    continue;
	}

	auto extra = std::make_unique<ExtraPass> ();
	extra->rendererIndex = i;
	extra->passOverride.combos = m_passOverride->combos;
	extra->passOverride.combos.erase ("TRAILRENDERER");
	if (renderer.name == "spritetrail") {
	    extra->passOverride.combos["TRAILRENDERER"] = 1;
	}
	extra->renderVar0 = glm::vec4 (renderer.length, renderer.maxLength, renderer.minLength, 0.0f);
	extra->pass = std::make_unique<Effects::CPass> (
	    *this, m_passFBOProvider, firstPass, extra->passOverride, m_passBinds, std::nullopt
	);
	extra->pass->setDestination (getScene ().getFBO ());
	extra->pass->setInput (getTexture () ?: getScene ().getContext ().resolveTexture ("util/white"));
	extra->pass->setModelViewProjectionMatrix (&m_drawMvpMatrix);
	extra->pass->setModelViewProjectionMatrixInverse (&m_drawMvpMatrixInverse);
	extra->pass->setModelMatrix (&m_drawModelMatrix);
	extra->pass->setViewProjectionMatrix (&m_viewProjectionMatrix);

	// the same buffers, but this program may place its attributes elsewhere
	GLint prevVAO = 0;
	glGetIntegerv (GL_VERTEX_ARRAY_BINDING, &prevVAO);
	glGenVertexArrays (1, &extra->vao);
	glBindVertexArray (extra->vao);
	glBindBuffer (GL_ARRAY_BUFFER, m_vbo);
	glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, m_ebo);
	bindSpriteAttributes (extra->pass->getProgramID ());
	glBindVertexArray (prevVAO);

	setupGeometryCallbacks (*extra->pass, extra->vao);
	setupParticleUniforms (
	    *extra->pass, extra->renderVar0, extra->orientationUp, extra->orientationRight, extra->orientationForward
	);
	m_extraPasses.push_back (std::move (extra));
    }
}

void CParticle::setupGeometryCallbacks (Effects::CPass& pass, GLuint vao) {
    pass.setGeometryCallback (
	// Setup attribs: save current VAO, bind particle VAO
	[this, vao] () {
	    glGetIntegerv (GL_VERTEX_ARRAY_BINDING, &m_prevVAO);
	    glBindVertexArray (vao);
	},
	// Draw geometry: indexed rendering
	[this] () {
	    // the quads arrive clockwise (y is flipped): with "cullmode": "normal" GL culled every one of them
	    // (2978204069's birds); WE draws them
	    glFrontFace (GL_CW);
	    glDrawElements (GL_TRIANGLES, m_activeIndexCount, GL_UNSIGNED_INT, nullptr);
	    glFrontFace (GL_CCW);
	},
	// Cleanup: restore previous VAO
	[this] () { glBindVertexArray (m_prevVAO); }
    );
}

void CParticle::setupParticleUniforms (
    Effects::CPass& pass, const glm::vec4& renderVar0, const glm::vec3& orientationUp,
    const glm::vec3& orientationRight, const glm::vec3& orientationForward
) {
    // Add particle-specific uniforms from common_particles.h that CPass doesn't provide
    // These are pointer-based: CPass reads the current value each frame
    pass.addUniform ("g_ModelMatrixInverse", &m_drawModelMatrixInverse);
    pass.addUniform ("g_OrientationUp", &orientationUp);
    pass.addUniform ("g_OrientationRight", &orientationRight);
    pass.addUniform ("g_OrientationForward", &orientationForward);
    pass.addUniform ("g_ViewUp", &m_viewUp);
    pass.addUniform ("g_ViewRight", &m_viewRight);
    pass.addUniform ("g_EyePosition", &m_eyePosition);
    pass.addUniform ("g_RenderVar0", &renderVar0);
    pass.addUniform ("g_RenderVar1", &m_renderVar1);

    // REFRACT: set g_RefractAmount (shader default 0.05, may not be applied by CPass's parameter system)
    if (m_hasRefract) {
	pass.addUniform ("g_RefractAmount", &m_refractAmount);
    }
}

void CParticle::updateObjectTransform () {
    // a 3D scene's world isn't centred on the canvas
    if (getScene ().getScene ().camera.projection.isPerspective) {
	m_transformedOrigin = glm::vec3 (this->worldMatrixYDown (m_particle)[3]);
	return;
    }
    // Convert origin from screen space to centered space
    // Projection uses ortho(-width/2, width/2, -height/2, height/2)
    // but particle origins are in screen space where (0,0) is top-left
    // through the parent chain: 3233141951's eye flames (593, 363) sit at -141,-72 under group 596
    glm::vec3 origin = this->resolveTransform (m_particle).origin;
    origin.x -= getScene ().getCamera ().getWidth () / 2.0f;
    origin.y = getScene ().getCamera ().getHeight () / 2.0f - origin.y;
    m_transformedOrigin = origin;

    const auto* parent
	= m_particle.parent.has_value () ? this->getScene ().getObject (m_particle.parent.value ()) : nullptr;
    if (parent != nullptr) {
	const auto transform = this->resolveTransform (parent->getObject ());
	m_parentScale = transform.scale;
	m_parentAngle = transform.angle;
    }
}

void CParticle::updateMatrices () {
    // an eventfollow child's particles live in its parent's space
    if (m_follow != nullptr) {
	m_modelMatrix = m_follow->m_modelMatrix;
	m_modelMatrixInverse = m_follow->m_modelMatrixInverse;
	m_viewProjectionMatrix = m_follow->m_viewProjectionMatrix;
	m_mvpMatrix = m_follow->m_mvpMatrix;
	m_mvpMatrixInverse = m_follow->m_mvpMatrixInverse;
	m_viewUp = m_follow->m_viewUp;
	m_viewRight = m_follow->m_viewRight;
	m_eyePosition = m_follow->m_eyePosition;
	this->updateDrawMatrices ();
	this->updateParticleRenderVars ();
	return;
    }
    if (m_staticParent != nullptr) {
	// a static child: its own transform inside the parent's object space (parallax comes with it)
	m_modelMatrix = m_staticParent->m_modelMatrix * m_childLocal;
    } else if (m_eventParent != nullptr) {
	m_modelMatrix
	    = m_eventParent->isWorldSpace () ? m_childLocal : m_eventParent->m_modelMatrix * m_childLocal;
    } else if (getScene ().getScene ().camera.projection.isPerspective) {
	m_modelMatrix = this->worldMatrixYDown (m_particle);
    } else {
	// the parent chain's scale too, as image layers get it: 3354366708's star trails (Circular
	// Particles, sphererandom 1600) sit under background 145 at scale 2 and drew half size without it
	// and its turn: 3232289987's torches lean up-left with their parent 2953 (0.7 rad)
	glm::vec3 scale = m_particle.scale->value->getVec3 ();
	glm::vec3 angles = m_particle.angles->value->getVec3 ();

	m_modelMatrix = glm::mat4 (1.0f);
	m_modelMatrix = glm::translate (m_modelMatrix, m_transformedOrigin);
	this->applyParallaxToModelMatrix ();

	if (m_parentAngle != 0.0f) {
	    m_modelMatrix = glm::rotate (m_modelMatrix, -m_parentAngle, glm::vec3 (0, 0, 1));
	    m_modelMatrix = glm::scale (m_modelMatrix, m_parentScale);
	} else {
	    scale *= m_parentScale;
	}

	// Negate X and Z rotations to account for Y-flipped coordinate system
	m_modelMatrix = glm::rotate (m_modelMatrix, -angles.z, glm::vec3 (0, 0, 1));
	m_modelMatrix = glm::rotate (m_modelMatrix, angles.y, glm::vec3 (0, 1, 0));
	m_modelMatrix = glm::rotate (m_modelMatrix, -angles.x, glm::vec3 (1, 0, 0));
	m_modelMatrix = glm::scale (m_modelMatrix, scale);
    }
    m_modelMatrixInverse = glm::inverse (m_modelMatrix);

    this->updateParticleViewProjection ();
    m_mvpMatrix = m_viewProjectionMatrix * m_modelMatrix;
    m_mvpMatrixInverse = glm::inverse (m_mvpMatrix);

    m_viewUp = glm::vec3 (0.0f, 1.0f, 0.0f);
    m_viewRight = glm::vec3 (1.0f, 0.0f, 0.0f);

    this->updateDrawMatrices ();
    this->updateParticleRenderVars ();
}

void CParticle::computeOrientationBasis (
    const ParticleRenderer& renderer, const glm::mat4& drawModel, glm::vec3& outUp, glm::vec3& outRight,
    glm::vec3& outForward
) const {
    // WE 2.9.23 FUN_140202920: compute g_OrientationForward/Right/Up in WE Y-up object space via M^T
    // (where M is the current draw model matrix's 3x3), then conjugate by S_y = diag(1, -1, 1) into the
    // fork's Y-down particle space.
    glm::mat3 flip (1.0f);
    flip[1][1] = -1.0f;
    const glm::mat3 M = flip * glm::mat3 (drawModel) * flip;

    const auto& camera = getScene ().getCamera ();
    const glm::vec3 viewFwd = camera.getWorldViewForward ();
    const glm::vec3 viewUp = camera.getWorldViewUp ();
    const bool lockToObject = (renderer.flags & 1u) == 0u;

    glm::vec3 fwd (0.0f, 0.0f, 1.0f);
    glm::vec3 up (0.0f, 1.0f, 0.0f);
    switch (renderer.orientation) {
	case ParticleRenderer::Orientation::Screen:
	    fwd = -viewFwd;
	    up = lockToObject ? (M * glm::vec3 (0.0f, 1.0f, 0.0f)) : viewUp;
	    up -= glm::dot (fwd, up) * fwd;
	    break;
	case ParticleRenderer::Orientation::Upright: {
	    up = lockToObject ? (M * renderer.axis) : glm::vec3 (0.0f, 1.0f, 0.0f);
	    const glm::vec3 rightTmp = glm::cross (viewFwd, up);
	    fwd = glm::cross (rightTmp, up);
	    break;
	}
	case ParticleRenderer::Orientation::Fixed:
	    fwd = lockToObject ? (M * renderer.axis) : renderer.axis;
	    up = lockToObject ? (M * renderer.axisUp) : renderer.axisUp;
	    break;
    }

    const glm::mat3 MT = glm::transpose (M);
    glm::vec3 fwdObj = MT * fwd;
    glm::vec3 upObj = MT * up;
    glm::vec3 rightObj = glm::cross (upObj, fwdObj);

    auto safeNorm = [] (const glm::vec3& v, const glm::vec3& fallback) {
	const float len2 = glm::dot (v, v);
	return len2 > 1e-20f ? v * (1.0f / std::sqrt (len2)) : fallback;
    };
    fwdObj = safeNorm (fwdObj, glm::vec3 (0.0f, 0.0f, 1.0f));
    rightObj = safeNorm (rightObj, glm::vec3 (1.0f, 0.0f, 0.0f));
    upObj = safeNorm (upObj, glm::vec3 (0.0f, 1.0f, 0.0f));

    const glm::vec3 sy (1.0f, -1.0f, 1.0f);
    outForward = fwdObj * sy;
    outRight = rightObj * sy;
    outUp = upObj * sy;
}

void CParticle::updateDrawMatrices () {
    // WE (decompile 2026-11-12, FUN_1402366f0): a system with flags & 1 swaps the model-matrix stack
    // top for the scene root while it draws. Its spawn offsets and velocities went through the full
    // object matrix (scale included), its sizes did not. The fork simulates in object space, so the
    // object matrix moves to the CPU (renderSprites/renderRope) and the pass gets no model transform.
    // m_modelMatrix keeps the object matrix for the emitters, gravity and eventfollow children.
    // Children follow their own flag: star_shine (flags 0) under Meteors still draws in its parent's
    // object space.
    if (isWorldSpace ()) {
	m_drawModelMatrix = glm::mat4 (1.0f);
	m_drawModelMatrixInverse = glm::mat4 (1.0f);
	m_drawMvpMatrix = m_viewProjectionMatrix;
	m_drawMvpMatrixInverse = glm::inverse (m_viewProjectionMatrix);
    } else {
	m_drawModelMatrix = m_modelMatrix;
	m_drawModelMatrixInverse = m_modelMatrixInverse;
	m_drawMvpMatrix = m_mvpMatrix;
	m_drawMvpMatrixInverse = m_mvpMatrixInverse;
    }

    if (const CParticle& root = this->drawRoot (); root.m_redirectFBO != nullptr) {
	m_drawMvpMatrix = root.m_redirectToTarget * m_drawMvpMatrix;
    }

    static const ParticleRenderer defaultRenderer {};
    const ParticleRenderer& primaryRenderer
	= m_particle.renderers.empty () ? defaultRenderer : m_particle.renderers[0];
    this->computeOrientationBasis (
	primaryRenderer, m_drawModelMatrix, m_orientationUp, m_orientationRight, m_orientationForward
    );
    for (const auto& extra : m_extraPasses) {
	const ParticleRenderer& r = extra->rendererIndex < m_particle.renderers.size ()
	    ? m_particle.renderers[extra->rendererIndex]
	    : defaultRenderer;
	this->computeOrientationBasis (
	    r, m_drawModelMatrix, extra->orientationUp, extra->orientationRight, extra->orientationForward
	);
    }
}

const CParticle& CParticle::drawRoot () const {
    const CParticle* current = this;

    while (const CParticle* parent = current->m_follow != nullptr ? current->m_follow
	       : current->m_staticParent != nullptr		       ? current->m_staticParent
								       : current->m_eventParent) {
	current = parent;
    }

    return *current;
}

void CParticle::drawPass () {
    const CParticle& root = this->drawRoot ();

    const auto draw = [&root, this] (Effects::CPass& pass) {
	if (root.m_redirectFBO == nullptr) {
	    pass.render ();
	    return;
	}

	pass.setDestination (root.m_redirectFBO);
	beginRedirectedDraw (root.m_redirectAlpha);
	pass.render ();
	endRedirectedDraw ();
	pass.setDestination (getScene ().getFBO ());
    };

    draw (*m_pass);
    for (const auto& extra : m_extraPasses) {
	draw (*extra->pass);
    }
}

void CParticle::applyParallaxToModelMatrix () {
    if (!getScene ().getScene ().camera.parallax.enabled
	|| getScene ().getContext ().getApp ().getContext ().settings.mouse.disableparallax) {
	return;
    }

    const float parallaxAmount = getScene ().getScene ().camera.parallax.amount->value->getFloat ();
    glm::vec2 depth = m_particle.parallaxDepth->value->getVec2 ();
    constexpr float minimumParticleDepth = 0.65f;
    if (std::abs (depth.x) < minimumParticleDepth) {
	depth.x = depth.x < 0.0f ? -minimumParticleDepth : minimumParticleDepth;
    }
    if (std::abs (depth.y) < minimumParticleDepth) {
	depth.y = depth.y < 0.0f ? -minimumParticleDepth : minimumParticleDepth;
    }

    const glm::vec2* displacement = getScene ().getParallaxDisplacement ();
    const float referenceSize = static_cast<float> (getScene ().getWidth ());
    const glm::vec3 parallaxOffset {
	(depth.x + parallaxAmount) * displacement->x * referenceSize,
	(depth.y + parallaxAmount) * displacement->y * referenceSize,
	0.0f,
    };
    m_modelMatrix = glm::translate (m_modelMatrix, parallaxOffset);
}

void CParticle::updateParticleViewProjection () {
    if (getScene ().getScene ().camera.projection.isPerspective) {
	const auto& camera = getScene ().getCamera ();
	m_viewProjectionMatrix = camera.getProjection ();
	m_eyePosition = camera.getWorldEye () * glm::vec3 (1.0f, -1.0f, 1.0f);
    } else if ((m_particle.flags & 4) != 0) {
	// Perspective particles use a dedicated perspective projection
	std::tie (m_viewProjectionMatrix, m_eyePosition) = getScene ().getCamera ().getOverridePerspective ();
    } else {
	std::tie (m_viewProjectionMatrix, m_eyePosition) = getScene ().getCamera ().getFlat ();
    }
}

void CParticle::updateParticleRenderVars () {
    m_renderVar0 = glm::vec4 (m_trailLength, m_trailMaxLength, m_trailMinLength, 0.0f);

    if (m_spritesheetFrames > 0 && m_spritesheetCols > 0 && m_spritesheetRows > 0) {
	float frameWidth = 1.0f / static_cast<float> (m_spritesheetCols);
	float frameHeight = 1.0f / static_cast<float> (m_spritesheetRows);
	// one cell in UV of the padded GL texture, as WE passes it. 1/cols was right only for a sheet
	// that fills its texture: 3460798524's 450x400 sheet in 512x512 drew a quarter of four
	// neighbouring glyphs per particle
	if (m_spritesheetCell.x > 0.0f) {
	    frameWidth = m_spritesheetCell.x / m_spritesheetTexture.x;
	    frameHeight = m_spritesheetCell.y / m_spritesheetTexture.y;
	    if (m_pass != nullptr) {
		m_pass->setTexture0ResolutionOverride (
		    glm::vec4 (m_spritesheetTexture, m_spritesheetAtlas)
		);
		for (const auto& extra : m_extraPasses) {
		    extra->pass->setTexture0ResolutionOverride (
			glm::vec4 (m_spritesheetTexture, m_spritesheetAtlas)
		    );
		}
	    }
	}
	float textureRatio = 1.0f;
	if (const auto texture = getTexture ()) {
	    // Use atlas dimensions (from resolution vec4) for textureRatio, NOT getRealWidth/Height
	    // which returns per-frame dimensions for animated textures. The shader needs the
	    // per-frame pixel aspect ratio: (atlasH * frameHeight) / (atlasW * frameWidth).
	    const glm::vec4* res = texture->getResolution ();
	    float w = res->x; // atlas/GL texture width
	    float h = res->y; // atlas/GL texture height
	    if (w > 0.0f) {
		textureRatio = (h * frameHeight) / (w * frameWidth);
	    }
	}
	m_renderVar1 = glm::vec4 (frameWidth, frameHeight, static_cast<float> (m_spritesheetFrames), textureRatio);
    } else {
	// No spritesheet - texture ratio is height/width
	float textureRatio = 1.0f;
	if (const auto texture = getTexture ()) {
	    float w = static_cast<float> (texture->getRealWidth ());
	    float h = static_cast<float> (texture->getRealHeight ());
	    if (w > 0.0f) {
		textureRatio = h / w;
	    }
	}
	m_renderVar1 = glm::vec4 (0.0f, 0.0f, 0.0f, textureRatio);
    }
}

void CParticle::renderSprites () {
    if (m_particleCount == 0 || m_pass == nullptr) {
	return;
    }

    // Count alive particles
    uint32_t aliveCount = 0;
    for (uint32_t i = 0; i < m_particleCount; i++) {
	if (m_particles[i].alive) {
	    aliveCount++;
	}
    }

    if (aliveCount == 0) {
	return;
    }

    reserveQuads (aliveCount, SPRITE_FLOATS_PER_VERTEX);

    // matrices first: a world-space system bakes the object matrix into its vertices
    updateMatrices ();
    const bool world = isWorldSpace ();
    const glm::mat3 velXf (m_modelMatrix);

    // Build vertex data in WP shader layout:
    // a_Position(3) + a_TexCoordVec4(uv.x, uv.y, rotZ, size)(4) + a_Color(4)
    //   + a_TexCoordVec4C1(vel.x, vel.y, vel.z, lifetime)(4) + a_TexCoordC2(rotX, rotY)(2) = 17 floats
    uint32_t vertexIndex = 0;
    uint32_t indexOffset = 0;

    for (uint32_t i = 0; i < m_particleCount; i++) {
	const auto& p = m_particles[i];
	if (!p.alive) {
	    continue;
	}

	// Skip particles with invalid values
	if (!std::isfinite (p.position.x) || !std::isfinite (p.position.y) || !std::isfinite (p.position.z)
	    || !std::isfinite (p.size) || p.size <= 0.0f || p.size > 10000.0f) {
	    continue;
	}

	// Compute the lifetime value for the WP shader's ComputeSpriteFrame.
	// The shader computes: floor(frac(lifetime) * numFrames) to get current frame,
	// and frac(lifetime * numFrames) for the blend factor between frames.
	// We encode the CPU-computed p.frame (which accounts for sequenceMultiplier
	// and animation mode) into the lifetime value the shader expects.
	float lifetime = p.getLifetimePos ();

	if (m_spritesheetFrames > 0 && p.frame >= 0.0f) {
	    if (m_particle.animationMode == "randomframe") {
		// Center within the frame to avoid floating-point edge cases
		lifetime = (p.frame + 0.5f) / static_cast<float> (m_spritesheetFrames);
	    } else {
		// Encode frame index + fractional blend: shader reconstructs via
		// floor(lifetime * numFrames) = current frame,
		// frac(lifetime * numFrames) = blend toward next frame
		lifetime = p.frame / static_cast<float> (m_spritesheetFrames);
	    }
	}

	const glm::vec3 pos = world ? glm::vec3 (m_modelMatrix * glm::vec4 (p.position, 1.0f)) : p.position;
	const glm::vec3 vel = world ? velXf * p.velocity : p.velocity;

	auto addVertex = [&] (float u, float v) {
	    const uint32_t base = vertexIndex * SPRITE_FLOATS_PER_VERTEX;
	    // a_Position (vec3)
	    m_vertices[base + 0] = pos.x;
	    m_vertices[base + 1] = pos.y;
	    m_vertices[base + 2] = pos.z;
	    // a_TexCoordVec4 (vec4: uv.x, uv.y, rotZ, size)
	    m_vertices[base + 3] = u;
	    m_vertices[base + 4] = v;
	    m_vertices[base + 5] = p.rotation.z;
	    m_vertices[base + 6] = p.size;
	    // a_Color (vec4: r, g, b, a)
	    m_vertices[base + 7] = p.color.r;
	    m_vertices[base + 8] = p.color.g;
	    m_vertices[base + 9] = p.color.b;
	    m_vertices[base + 10] = p.alpha;
	    // a_TexCoordVec4C1 (vec4: vel.x, vel.y, vel.z, lifetime)
	    m_vertices[base + 11] = vel.x;
	    m_vertices[base + 12] = vel.y;
	    m_vertices[base + 13] = vel.z;
	    m_vertices[base + 14] = lifetime;
	    // a_TexCoordC2 (vec2: rotX, rotY)
	    m_vertices[base + 15] = p.rotation.x;
	    m_vertices[base + 16] = p.rotation.y;
	    vertexIndex++;
	};

	// 4 vertices for quad corners
	uint32_t baseVertex = vertexIndex;
	addVertex (0.0f, 1.0f); // 0: Bottom-left
	addVertex (1.0f, 1.0f); // 1: Bottom-right
	addVertex (1.0f, 0.0f); // 2: Top-right
	addVertex (0.0f, 0.0f); // 3: Top-left

	// 6 indices forming 2 triangles
	m_indices[indexOffset++] = baseVertex + 0;
	m_indices[indexOffset++] = baseVertex + 1;
	m_indices[indexOffset++] = baseVertex + 2;
	m_indices[indexOffset++] = baseVertex + 2;
	m_indices[indexOffset++] = baseVertex + 3;
	m_indices[indexOffset++] = baseVertex + 0;
    }

    m_activeIndexCount = static_cast<GLsizei> (indexOffset);
    if (m_activeIndexCount == 0) {
	return;
    }

#if !NDEBUG
    std::string str = "Particles ";
    str += this->getParticle ().name + " (" + std::to_string (this->getId ()) + ", " + this->getParticle ().particleFile
	+ ")";
    glPushDebugGroup (GL_DEBUG_SOURCE_APPLICATION, 0, -1, str.c_str ());
#endif

    // Upload vertex and index data
    glBindBuffer (GL_ARRAY_BUFFER, m_vbo);
    glBufferData (
	GL_ARRAY_BUFFER, static_cast<GLsizeiptr> (vertexIndex * SPRITE_FLOATS_PER_VERTEX * sizeof (float)),
	m_vertices.data (), GL_DYNAMIC_DRAW
    );

    glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, m_ebo);
    glBufferData (
	GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr> (indexOffset * sizeof (uint32_t)), m_indices.data (),
	GL_DYNAMIC_DRAW
    );

    // For REFRACT: blit current scene content into the copy FBO before rendering.
    // This gives the shader a snapshot of what's behind the particles for refraction,
    // without a feedback loop (rendering to scene FBO while reading from copy FBO).
    if (m_hasRefract && m_refractFBO) {
	auto sceneFBO = getScene ().getFBO ();
	GLint w = static_cast<GLint> (sceneFBO->getRealWidth ());
	GLint h = static_cast<GLint> (sceneFBO->getRealHeight ());
	glBindFramebuffer (GL_READ_FRAMEBUFFER, sceneFBO->getFramebuffer ());
	glBindFramebuffer (GL_DRAW_FRAMEBUFFER, m_refractFBO->getFramebuffer ());
	glBlitFramebuffer (0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }

    // The shader's ComputeParticleTrailTangents produces a right vector with a Z component
    // (from cross(eyeDirection, velocity) where eyeDirection has XY offset from model transform).
    // For 2D/ortho particles at z≈0, the ortho near plane sits at ndc.z=-1 — any Z offset from
    // the right vector pushes vertices past the near plane, causing half the quad to be clipped.
    // GL_DEPTH_CLAMP prevents near/far clipping by clamping depth instead.
    glEnable (GL_DEPTH_CLAMP);

    // CPass::render() handles: FBO binding, texture setup, uniforms, blending, draw call, cleanup
    this->drawPass ();

    glDisable (GL_DEPTH_CLAMP);

#if !NDEBUG
    glPopDebugGroup ();
#endif
}

void CParticle::startUp (double time) {
    // Emitters and gravity read the model matrix (screen-space offset/gravity), which is otherwise first set
    // at the first draw, after this
    updateMatrices ();
    if (m_particle.startTime > 0.0f) {
	warmUp (time);
    }
    // each static child runs its own starttime, not its parent's (WE 2.9.23 FUN_1402093c0, once per system)
    for (auto& child : m_children) {
	if (child.isStatic) {
	    child.system->startUp (time);
	}
    }
}

void CParticle::warmUp (double endTime) {
    // WE FUN_14022ebe0 (system setup): the whole starttime, no cap, in fixed steps of 0.05 s for
    // systems with maxcount < 500 and 0.2 s from 500 up (t = 0; do { step; t += dt } while
    // (t < starttime)). Then every ropetrail history collapses to the particle's current position,
    // so trails grow back from nothing instead of starting full length. The fork used to step
    // 1/30 s capped at 120 s and kept the histories: 3354366708's star trails (starttime 300,
    // maxcount 1000) were too dim with the cap and too bright without it (wallpaper/PROGRESS.md
    // 2026-12-06)
    const float step = m_particle.maxCount < 500 ? 0.05f : 0.2f;
    int steps = 0;
    float t = 0.0f;
    do {
	steps++;
	t += step;
    } while (t < m_particle.startTime);
    m_time = endTime - static_cast<double> (step) * steps;
    m_warmingUp = true;
    for (int i = 0; i < steps; i++) {
	m_time += step;
	update (step);
    }
    m_warmingUp = false;
    m_time = endTime;
    if (m_ropeTrail) {
	for (uint32_t i = 0; i < m_particleCount; i++) {
	    m_particles[i].trail[0] = m_particles[i].position;
	    m_particles[i].trailCount = 1;
	}
	m_ropeTrailTimer = 0.0f;
    }
}

void CParticle::updateRopeTrails (float dt) {
    // One clock for the whole system, as WE's shader expects (g_RenderVar0.z is a single
    // "segment time offset"): every interval, each particle's position is pushed to its history.
    // "length" is the trail's duration in seconds, split into "segments" snapshots; one extra point
    // is kept so the tail can be trimmed smoothly (renderRope) instead of jumping a segment at a time.
    const float interval = std::max (m_trailLength, 0.001f) / static_cast<float> (m_ropeSegments);
    const int capacity = m_ropeSegments + 1;

    // a new particle starts its history where it spawned
    for (uint32_t i = 0; i < m_particleCount; i++) {
	auto& p = m_particles[i];
	if (p.trailCount == 0) {
	    p.trail[0] = p.position;
	    p.trailCount = 1;
	}
    }

    m_ropeTrailTimer += dt;
    while (m_ropeTrailTimer >= interval) {
	m_ropeTrailTimer -= interval;

	for (uint32_t i = 0; i < m_particleCount; i++) {
	    auto& p = m_particles[i];
	    const int keep = std::min (p.trailCount, capacity - 1);
	    for (int k = keep; k > 0; k--) {
		p.trail[k] = p.trail[k - 1];
	    }
	    p.trail[0] = p.position;
	    p.trailCount = keep + 1;
	}
    }
}

void CParticle::renderRope () {
    if (m_pass == nullptr || m_particleCount < (m_ropeTrail ? 1u : 2u)) {
	return;
    }

    // Rope vertex layout (26 floats per vertex, THICKFORMAT):
    // [0-3]   a_PositionVec4:   startPos.xyz, sizeStart
    // [4-7]   a_TexCoordVec4:   endPos.xyz, trailLength
    // [8-11]  a_TexCoordVec4C1: CP0.xyz, trailPosition
    // [12-15] a_TexCoordVec4C2: CP1.xyz, sizeEnd
    // [16-19] a_TexCoordVec4C3: colorEnd.rgba
    // [20-21] a_TexCoordC4:     uvs.xy
    // [22-25] a_Color:          colorStart.rgba
    struct RopePoint {
	glm::vec3 position;
	float size;
	glm::vec4 color;
	float v = -1.0f; // texture v at this point (ropetrail: age / tail age); < 0 = by point index
    };

    // matrices first: a world-space system bakes the object matrix into its vertices
    updateMatrices ();
    const bool world = isWorldSpace ();

    const int subdivision = std::max (1, m_ropeSubdivision);
    uint32_t vertexIndex = 0;
    uint32_t indexOffset = 0;

    // Catmull-Rom spline evaluation
    auto catmullRom = [] (const glm::vec3& p0, const glm::vec3& p1, const glm::vec3& p2, const glm::vec3& p3,
			  float t) -> glm::vec3 {
	float t2 = t * t, t3 = t2 * t;
	return 0.5f
	    * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2
	       + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
    };

    // one rope through `chain`, subdivided with Catmull-Rom so it curves instead of kinking
    auto appendChain = [&] (const std::vector<RopePoint>& chain) {
    const uint32_t aliveCount = static_cast<uint32_t> (chain.size ());
    if (aliveCount < 2) {
	return;
    }
    const uint32_t numSegments = aliveCount - 1;

    // First pass: evaluate spline to get all interpolated points
    const uint32_t totalPoints = numSegments * subdivision + 1;
    std::vector<glm::vec3> splinePositions (totalPoints);
    std::vector<float> splineSizes (totalPoints);
    std::vector<glm::vec4> splineColors (totalPoints); // rgba
    const bool byAge = chain.front ().v >= 0.0f;
    std::vector<float> splineV (byAge ? totalPoints : 0);

    for (uint32_t i = 0; i < numSegments; i++) {
	const auto& p1 = chain[i];
	const auto& p2 = chain[i + 1];
	const auto& p0 = (i > 0) ? chain[i - 1] : p1;
	const auto& p3 = (i + 2 < aliveCount) ? chain[i + 2] : p2;

	for (int k = 0; k < subdivision; k++) {
	    float t = static_cast<float> (k) / static_cast<float> (subdivision);
	    uint32_t idx = i * subdivision + k;

	    splinePositions[idx] = catmullRom (p0.position, p1.position, p2.position, p3.position, t);
	    splineSizes[idx] = glm::mix (p1.size, p2.size, t);
	    splineColors[idx] = glm::mix (p1.color, p2.color, t);
	    if (byAge) splineV[idx] = glm::mix (p1.v, p2.v, t);
	}
    }
    if (byAge) splineV[totalPoints - 1] = chain[aliveCount - 1].v;
    splinePositions[totalPoints - 1] = chain[aliveCount - 1].position;
    splineSizes[totalPoints - 1] = chain[aliveCount - 1].size;
    splineColors[totalPoints - 1] = chain[aliveCount - 1].color;
    // Catmull-Rom is affine-invariant, so transforming the evaluated points equals transforming the chain
    if (world) {
	for (auto& q : splinePositions) {
	    q = glm::vec3 (m_modelMatrix * glm::vec4 (q, 1.0f));
	}
    }

    // Second pass: build quads from consecutive spline points.
    // The shader computes UV.v from trailPosition / (trailLength - 1), consuming
    // 1/(trailLength-1) of UV space per quad. Express trailLength and trailPosition
    // in sub-segment units so each sub-segment quad gets the correct UV slice.
    // UV scale divides the effective length, making UVs exceed [0,1] → texture repeats.
    const uint32_t totalSubSegments = totalPoints - 1;
    reserveQuads (vertexIndex / 4 + totalSubSegments, ROPE_FLOATS_PER_VERTEX);
    const float uvScale = (m_ropeUVScale > 0.0f) ? m_ropeUVScale : 1.0f;
    const float trailLength = static_cast<float> (totalSubSegments) / uvScale + 1.0f;
    const float usableLength = trailLength - 1.0f;

    // UV smoothing: distribute UV proportional to arc length instead of uniform index.
    // Per wiki: only when all particle lifetimes match and scrolling is disabled.
    const bool useSmoothing = m_ropeUVSmoothing && m_uniformLifetimes && !m_ropeUVScrolling;
    std::vector<float> cumulativeArcLength;
    float totalArcLength = 0.0f;

    if (useSmoothing) {
	cumulativeArcLength.resize (totalPoints, 0.0f);
	for (uint32_t i = 1; i < totalPoints; i++) {
	    totalArcLength += glm::distance (splinePositions[i], splinePositions[i - 1]);
	    cumulativeArcLength[i] = totalArcLength;
	}
    }

    // UV scrolling: shift UV along the rope over time (1 UV cycle per second)
    float scrollOffset = 0.0f;
    if (m_ropeUVScrolling && usableLength > 0.0f) {
	scrollOffset = static_cast<float> (std::fmod (g_SceneTime, 10000.0)) * usableLength;
    }

    for (uint32_t s = 0; s < totalSubSegments; s++) {
	const glm::vec3& posStart = splinePositions[s];
	const glm::vec3& posEnd = splinePositions[s + 1];
	float sizeStart = splineSizes[s];
	float sizeEnd = splineSizes[s + 1];
	const glm::vec4& colorStart = splineColors[s];
	const glm::vec4& colorEnd = splineColors[s + 1];

	// Neighboring points for shader tangent computation (CP0/CP1)
	const glm::vec3& posPrev = (s > 0) ? splinePositions[s - 1] : posStart;
	const glm::vec3& posAfter = (s + 2 < totalPoints) ? splinePositions[s + 2] : posEnd;

	// Compute trailPosition for UV mapping
	float trailPosition;
	if (useSmoothing && totalArcLength > 0.0f) {
	    // Arc-length parameterization: map cumulative distance to sub-segment space
	    trailPosition = cumulativeArcLength[s] / totalArcLength * static_cast<float> (totalSubSegments);
	} else {
	    trailPosition = static_cast<float> (s);
	}
	trailPosition += scrollOffset;

	// ropetrail: WE's TRAILRENDERER branch lays the texture along the trail by AGE (v = 0 at the
	// head, 1 at the tail), so the newest, partial segment gets only its share. By index it got a
	// full 1/N slice however short it was, which squeezed the "drop" texture's thin tip into a few
	// pixels behind the head and made every trail step abruptly to full width (Frieren
	// 3444010160, 2026-11-27). The shader's plain branch maps a quad to v = 1 - P/U .. 1 - (P+1)/U,
	// so U and P are chosen per quad to give exactly [vStart, vEnd].
	float quadTrailLength = trailLength;
	if (byAge) {
	    const float vStart = splineV[s], vEnd = splineV[s + 1];
	    const float span = std::max (vStart - vEnd, 1e-6f);
	    const float u = 1.0f / span;
	    quadTrailLength = u + 1.0f;
	    trailPosition = (1.0f - vStart) * u;
	}

	auto addRopeVertex = [&] (float uvX, float uvY) {
	    const uint32_t base = vertexIndex * ROPE_FLOATS_PER_VERTEX;

	    // a_PositionVec4: startPos.xyz, sizeStart
	    m_vertices[base + 0] = posStart.x;
	    m_vertices[base + 1] = posStart.y;
	    m_vertices[base + 2] = posStart.z;
	    m_vertices[base + 3] = sizeStart;

	    // a_TexCoordVec4: endPos.xyz, trailLength
	    m_vertices[base + 4] = posEnd.x;
	    m_vertices[base + 5] = posEnd.y;
	    m_vertices[base + 6] = posEnd.z;
	    m_vertices[base + 7] = quadTrailLength;

	    // a_TexCoordVec4C1: CP0.xyz (neighbor before start), trailPosition
	    m_vertices[base + 8] = posPrev.x;
	    m_vertices[base + 9] = posPrev.y;
	    m_vertices[base + 10] = posPrev.z;
	    m_vertices[base + 11] = trailPosition;

	    // a_TexCoordVec4C2: CP1.xyz (neighbor after end), sizeEnd
	    m_vertices[base + 12] = posAfter.x;
	    m_vertices[base + 13] = posAfter.y;
	    m_vertices[base + 14] = posAfter.z;
	    m_vertices[base + 15] = sizeEnd;

	    // a_TexCoordVec4C3: colorEnd.rgba
	    m_vertices[base + 16] = colorEnd.r;
	    m_vertices[base + 17] = colorEnd.g;
	    m_vertices[base + 18] = colorEnd.b;
	    m_vertices[base + 19] = colorEnd.a;

	    // a_TexCoordC4: uvs.xy
	    m_vertices[base + 20] = uvX;
	    m_vertices[base + 21] = uvY;

	    // a_Color: colorStart.rgba
	    m_vertices[base + 22] = colorStart.r;
	    m_vertices[base + 23] = colorStart.g;
	    m_vertices[base + 24] = colorStart.b;
	    m_vertices[base + 25] = colorStart.a;

	    vertexIndex++;
	};

	// Quad: 4 vertices (left/right at start/end of segment)
	uint32_t baseVertex = vertexIndex;
	addRopeVertex (0.0f, 0.0f); // left at start
	addRopeVertex (1.0f, 0.0f); // right at start
	addRopeVertex (1.0f, 1.0f); // right at end
	addRopeVertex (0.0f, 1.0f); // left at end

	// 2 triangles
	m_indices[indexOffset++] = baseVertex + 0;
	m_indices[indexOffset++] = baseVertex + 1;
	m_indices[indexOffset++] = baseVertex + 2;
	m_indices[indexOffset++] = baseVertex + 2;
	m_indices[indexOffset++] = baseVertex + 3;
	m_indices[indexOffset++] = baseVertex + 0;
    }

    };

    std::vector<RopePoint> chain;

    if (!m_ropeTrail) {
	// Array is already in spawn order (oldest at index 0) thanks to order-preserving
	// compaction in update(). All particles in [0, m_particleCount) are alive.
	chain.reserve (m_particleCount);
	for (uint32_t i = 0; i < m_particleCount; i++) {
	    const auto& p = m_particles[i];
	    chain.push_back ({ p.position, p.size, glm::vec4 (p.color, p.alpha) });
	}
	appendChain (chain);
    } else {
	// head = where the particle is now, then its history newest to oldest. Once the history is
	// full, the oldest segment is cut by how far the clock is into the current interval, so the
	// trail keeps a constant duration instead of losing a whole segment at each snapshot.
	const float interval = std::max (m_trailLength, 0.001f) / static_cast<float> (m_ropeSegments);
	const float frac = glm::clamp (m_ropeTrailTimer / interval, 0.0f, 1.0f);

	for (uint32_t i = 0; i < m_particleCount; i++) {
	    const auto& p = m_particles[i];
	    chain.clear ();
	    // .v holds the point's age here and becomes age / tail age below
	    chain.push_back ({ p.position, p.size, glm::vec4 (p.color, p.alpha), 0.0f });

	    for (int k = 0; k < p.trailCount; k++) {
		glm::vec3 pos = p.trail[k];
		// snapshot k was taken (timer + k * interval) ago; the spawn point is only p.age old.
		// The trimmed oldest point lands at k * interval = the trail's full duration.
		float age = m_ropeTrailTimer + static_cast<float> (k) * interval;
		if (k == m_ropeSegments && k > 0) {
		    pos = glm::mix (pos, p.trail[k - 1], frac);
		    age = static_cast<float> (k) * interval;
		}
		age = std::min (age, p.age);
		// the newest snapshot can sit on the head right after it was taken
		if (glm::distance (pos, chain.back ().position) < 0.01f || age <= chain.back ().v) {
		    continue;
		}
		chain.push_back ({ pos, p.size, glm::vec4 (p.color, p.alpha), age });
	    }

	    const float tailAge = chain.back ().v;
	    for (auto& q : chain) {
		q.v = tailAge > 0.0f ? q.v / tailAge : 0.0f;
	    }

	    if (m_ropeFadeAlpha || m_ropeFadeSize) {
		for (size_t k = 0; k < chain.size (); k++) {
		    const float keep = 1.0f - chain[k].v;
		    if (m_ropeFadeAlpha) chain[k].color.a *= keep;
		    if (m_ropeFadeSize) chain[k].size *= keep;
		}
	    }

	    // the rope's texture runs tail -> head (v = 0 at the oldest point): head-first, the "drop"
	    // texture's bright blunt end sat on the TAIL, so meteors read as flying backwards
	    // (Frieren 3444010160 vs real WE, Rella 3448877775's night meteors; 2026-11-12)
	    std::reverse (chain.begin (), chain.end ());
	    appendChain (chain);
	}
    }

    m_activeIndexCount = static_cast<GLsizei> (indexOffset);
    if (m_activeIndexCount == 0) {
	return;
    }

#if !NDEBUG
    std::string str = "Rope particles ";
    str += this->getParticle ().name + " (" + std::to_string (this->getId ()) + ", " + this->getParticle ().particleFile
	+ ")";
    glPushDebugGroup (GL_DEBUG_SOURCE_APPLICATION, 0, -1, str.c_str ());
#endif

    // Upload vertex and index data
    glBindBuffer (GL_ARRAY_BUFFER, m_vbo);
    glBufferData (
	GL_ARRAY_BUFFER, static_cast<GLsizeiptr> (vertexIndex * ROPE_FLOATS_PER_VERTEX * sizeof (float)),
	m_vertices.data (), GL_DYNAMIC_DRAW
    );

    glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, m_ebo);
    glBufferData (
	GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr> (indexOffset * sizeof (uint32_t)), m_indices.data (),
	GL_DYNAMIC_DRAW
    );

    // For REFRACT: blit current scene content into the copy FBO before rendering
    if (m_hasRefract && m_refractFBO) {
	auto sceneFBO = getScene ().getFBO ();
	GLint w = static_cast<GLint> (sceneFBO->getRealWidth ());
	GLint h = static_cast<GLint> (sceneFBO->getRealHeight ());
	glBindFramebuffer (GL_READ_FRAMEBUFFER, sceneFBO->getFramebuffer ());
	glBindFramebuffer (GL_DRAW_FRAMEBUFFER, m_refractFBO->getFramebuffer ());
	glBlitFramebuffer (0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }

    glEnable (GL_DEPTH_CLAMP);
    this->drawPass ();
    glDisable (GL_DEPTH_CLAMP);

#if !NDEBUG
    glPopDebugGroup ();
#endif
}
