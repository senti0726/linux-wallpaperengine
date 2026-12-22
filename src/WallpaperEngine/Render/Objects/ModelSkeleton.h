#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/mat4x3.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include "WallpaperEngine/Data/Model/Object.h"

namespace WallpaperEngine::Render::Objects {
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
    void update (const std::vector<Data::Model::ImageAnimationLayerUniquePtr>& layers, float time);

    /** bind space to posed space, per bone: what g_Bones holds */
    [[nodiscard]] const std::vector<glm::mat4x3>& getBones () const { return m_skin; }
    [[nodiscard]] size_t getAnimationCount () const { return m_animations.size (); }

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
    };

    [[nodiscard]] const Animation* findAnimation (uint32_t id) const;

    std::vector<Bone> m_bones = {};
    std::vector<Animation> m_animations = {};
    std::vector<glm::mat4x3> m_skin = {};
    /** each layer's unwrapped frame. Summed, not time * rate: a script can change a layer's rate as it plays */
    std::vector<double> m_frames = {};
    float m_time = 0.0f;
    bool m_posed = false;
};
} // namespace WallpaperEngine::Render::Objects
