#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/mat4x3.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/Object.h"

namespace WallpaperEngine::Render::Objects {
/** the events stored after an animation's tracks in a .mdl, in the bytes [from, to); puppets have them too */
std::vector<Data::Model::AnimationEvent> readAnimationEvents (const std::vector<char>& data, size_t from, size_t to);

/**
 * The skeleton (MDLS) and animations (MDLA) of a 3D .mdl, posed by the object's "animationlayers".
 *
 * Same file sections and layer rules as CImage's puppets, but posed on the GPU: WE's model shaders skin with
 * g_Bones when their SKINNING combo is on.
 */
class ModelSkeleton {
public:
    /** nullptr when the file has no usable skeleton; `from` is where the mesh blocks end */
    static std::unique_ptr<ModelSkeleton> load (const std::vector<char>& data, size_t from, const std::string& name);

    /** moves every layer's clock to `time` and rebuilds the bone matrices; once per frame is enough */
    void update (const std::vector<Data::Model::ImageAnimationLayerUniquePtr>& layers, double time);

    /** bind space to posed space, per bone: what g_Bones holds */
    [[nodiscard]] const std::vector<glm::mat4x3>& getBones () const { return m_skin; }
    /** an attachment point (MDAT) in the last posed frame, in the model's own space */
    [[nodiscard]] std::optional<glm::mat4> getAttachment (const std::string& name) const;
    [[nodiscard]] size_t getAnimationCount () const { return m_animations.size (); }

    /** the events the visible layers' animations passed since the last call */
    std::vector<Data::Model::AnimationEvent> takeEvents () { return std::exchange (m_passed, {}); }

    /** WE's IAnimationLayer: a layer's own clock, moved by scripts. `id` is the layer's animation */
    [[nodiscard]] uint32_t getFrameCount (uint32_t id) const;
    /** the frame shown, folded into the animation's length */
    [[nodiscard]] double getFrame (size_t layer, uint32_t id) const;
    [[nodiscard]] bool isPlaying (size_t layer) const;
    void setFrame (size_t layer, double frame);
    /** goes on, or starts over when a "single" had ended */
    void play (size_t layer);
    void pause (size_t layer);
    void stop (size_t layer);

private:
    struct Bone {
	int parent = -1;
	/** the pose without layers, and what additive layers are measured from */
	glm::mat4 restLocal = glm::mat4 (1.0f);
	glm::mat4 inverseBindWorld = glm::mat4 (1.0f);
    };

    struct Frame {
	glm::vec3 position = {};
	glm::quat rotation = glm::quat (1.0f, 0.0f, 0.0f, 0.0f);
	glm::vec3 scale = glm::vec3 (1.0f);
    };

    struct Animation {
	uint32_t id = 0;
	/** "loop", "mirror" or "single" */
	std::string mode = "loop";
	float fps = 30.0f;
	/** length in frames; a looping track's last sample repeats its first */
	uint32_t frameCount = 0;
	/** keyframes indexed [bone][frame] */
	std::vector<std::vector<Frame>> tracks = {};
	std::vector<Data::Model::AnimationEvent> events = {};

	/** an unwrapped frame folded into [0, frameCount] by the mode */
	[[nodiscard]] double fold (double position) const;
    };

    /** a layer's clock. Summed, not time * rate: a script can change a layer's rate as it plays */
    struct Clock {
	/** unwrapped */
	double frame = 0.0;
	/** the frame whose events have fired */
	double ticked = 0.0;
	bool playing = true;
	/** a "single" that reached its end */
	bool ended = false;
    };

    [[nodiscard]] const Animation* findAnimation (uint32_t id) const;

    std::vector<Bone> m_bones = {};
    std::vector<Animation> m_animations = {};
    std::vector<glm::mat4x3> m_skin = {};
    /** the posed bones themselves, without the bind pose taken out */
    std::vector<glm::mat4> m_world = {};
    /** attachment points: their bone, and their matrix in its space */
    std::map<std::string, std::pair<uint16_t, glm::mat4>> m_attachments = {};
    Clock& clock (size_t layer);
    std::vector<Clock> m_clocks = {};
    std::vector<Data::Model::AnimationEvent> m_passed = {};
    double m_time = 0.0;
    bool m_posed = false;
};
} // namespace WallpaperEngine::Render::Objects
