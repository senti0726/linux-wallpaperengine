#include "ModelSkeleton.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string_view>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/UserSetting.h"
#include "WallpaperEngine/Logging/Log.h"

using namespace WallpaperEngine::Render::Objects;

namespace {
/** bounds-checked cursor over the file; throws past the end */
class Reader {
public:
    Reader (const std::vector<char>& data, size_t cursor) : cursor (cursor), m_data (data) { }

    template <typename T> T read () {
	T value;
	this->bytes (&value, sizeof (T));
	return value;
    }

    void bytes (void* to, size_t size) {
	this->ensure (size);
	std::memcpy (to, m_data.data () + cursor, size);
	cursor += size;
    }

    std::string string () {
	const auto end = std::find (m_data.begin () + static_cast<ptrdiff_t> (std::min (cursor, m_data.size ())), m_data.end (), '\0');
	if (end == m_data.end ()) {
	    throw std::runtime_error ("unterminated string");
	}
	std::string value (m_data.data () + cursor, m_data.data () + (end - m_data.begin ()));
	cursor += value.size () + 1;
	return value;
    }

    void skip (size_t size) {
	this->ensure (size);
	cursor += size;
    }

    size_t cursor;

private:
    void ensure (size_t size) const {
	if (cursor > m_data.size () || size > m_data.size () - cursor) {
	    throw std::runtime_error ("unexpected end of file");
	}
    }

    const std::vector<char>& m_data;
};

constexpr size_t MARKER_SIZE = 9;
constexpr uint32_t FRAME_SIZE = sizeof (float) * 9;
} // namespace

std::unique_ptr<ModelSkeleton>
ModelSkeleton::load (const std::vector<char>& data, const size_t from, const std::string& name) {
    const std::string_view view (data.data (), data.size ());
    const size_t mdls = view.find ("MDLS000", from);
    if (mdls == std::string_view::npos) {
	return nullptr;
    }

    auto skeleton = std::make_unique<ModelSkeleton> ();
    uint32_t boneCount = 0;
    size_t bonesEnd = 0;
    try {
	Reader in (data, mdls + MARKER_SIZE);
	const char version = data.at (mdls + 7);
	in.read<uint32_t> (); // end of the section
	boneCount = in.read<uint32_t> ();
	if (boneCount == 0 || boneCount > 256) {
	    sLog.error ("Model ", name, " has ", boneCount, " bones, drawn unskinned");
	    return nullptr;
	}
	std::vector<glm::mat4> bindWorld (boneCount);
	for (uint32_t index = 0; index < boneCount; index++) {
	    // the bone's name comes first from MDLS0004 on; before, it is a single byte (empty)
	    if (version >= '4') {
		in.string ();
	    } else {
		in.skip (1);
	    }
	    in.read<uint32_t> (); // flags
	    const auto parent = in.read<int32_t> ();
	    if (in.read<uint32_t> () != sizeof (float) * 16 || parent < -1 || parent >= static_cast<int32_t> (index)) {
		throw std::runtime_error ("unknown bone record");
	    }
	    glm::mat4 local;
	    in.bytes (glm::value_ptr (local), sizeof (float) * 16);
	    in.string (); // descriptor
	    bindWorld[index] = parent >= 0 ? bindWorld[parent] * local : local;
	    skeleton->m_bones.push_back (
		{ .parent = parent, .restLocal = local, .inverseBindWorld = glm::inverse (bindWorld[index]) }
	    );
	}
	bonesEnd = in.cursor;

	// extra points, then a flag byte: 1 = one more matrix per bone, the stored rest pose
	if (version >= '2') {
	    const auto points = in.read<uint16_t> ();
	    for (uint16_t index = 0; index < points; index++) {
		in.string ();
		in.skip (sizeof (uint32_t) * 2 + sizeof (float) * 16);
	    }
	    if (in.read<uint8_t> () != 0) {
		std::vector<glm::mat4> rest (boneCount);
		in.bytes (rest.data (), sizeof (glm::mat4) * boneCount);
		for (uint32_t index = 0; index < boneCount; index++) {
		    skeleton->m_bones[index].restLocal = rest[index];
		}
	    }
	}
    } catch (const std::exception& e) {
	if (bonesEnd == 0) {
	    sLog.error ("Could not read the skeleton of model ", name, ": ", e.what ());
	    return nullptr;
	}
	sLog.error ("Rest pose of model ", name, " did not parse: ", e.what ());
    }

    const size_t mdla = view.find ("MDLA000", bonesEnd);
    if (mdla != std::string_view::npos) {
	try {
	    Reader in (data, mdla + MARKER_SIZE);
	    const size_t sectionEnd = std::min<size_t> (in.read<uint32_t> (), data.size ());
	    const auto count = in.read<uint32_t> ();

	    const auto readRecord = [&] (const size_t at) {
		in.cursor = at;
		Animation animation;
		animation.id = in.read<uint32_t> ();
		in.read<uint32_t> ();
		const auto title = in.string ();
		animation.mode = in.string ();
		// an animation made in WE's editor can leave its mode empty: it loops. 3737268876's Link lost his
		// "Glance" layer to it. The name guards against zero bytes read as a record
		if (animation.mode.empty () && !title.empty ()) {
		    animation.mode = "loop";
		}
		if (animation.mode != "loop" && animation.mode != "mirror" && animation.mode != "single") {
		    throw std::runtime_error ("unknown animation mode");
		}
		animation.fps = in.read<float> ();
		if (!(animation.fps > 0.0f)) {
		    animation.fps = 30.0f;
		}
		animation.frameCount = in.read<uint32_t> ();
		in.read<uint32_t> ();
		if (in.read<uint32_t> () != boneCount) {
		    throw std::runtime_error ("track count differs from the bone count");
		}
		for (uint32_t track = 0; track < boneCount; track++) {
		    in.read<uint32_t> (); // flags
		    const auto bytes = in.read<uint32_t> ();
		    if (bytes == 0 || bytes % FRAME_SIZE != 0 || in.cursor + bytes > sectionEnd) {
			throw std::runtime_error ("bad track size");
		    }
		    std::vector<Frame> frames (bytes / FRAME_SIZE);
		    for (auto& frame : frames) {
			const auto raw = in.read<std::array<float, 9>> ();
			frame.position = { raw[0], raw[1], raw[2] };
			// Rz * Ry * Rx: the only order that rebuilds all 79 bind matrices of 3706286085's Sonic
			frame.rotation = glm::normalize (glm::quat (glm::vec3 (raw[3], raw[4], raw[5])));
			frame.scale = { raw[6], raw[7], raw[8] };
		    }
		    if (track > 0 && frames.size () != animation.tracks.front ().size ()) {
			throw std::runtime_error ("tracks differ in length");
		    }
		    animation.tracks.push_back (std::move (frames));
		}
		const auto samples = static_cast<uint32_t> (animation.tracks.front ().size ());
		if (animation.frameCount == 0 || animation.frameCount >= samples) {
		    animation.frameCount = samples - 1;
		}
		return animation;
	    };

	    size_t at = in.cursor;
	    for (uint32_t index = 0; index < count; index++) {
		// version-dependent metadata sits between records: step to the next byte where a whole one parses
		for (;; at++) {
		    if (at >= sectionEnd) {
			throw std::runtime_error ("could not find animation " + std::to_string (index));
		    }
		    try {
			skeleton->m_animations.push_back (readRecord (at));
			at = in.cursor;
			break;
		    } catch (const std::exception&) {
			if (index == 0) {
			    throw;
			}
		    }
		}
	    }
	} catch (const std::exception& e) {
	    sLog.error ("Animations of model ", name, ": ", e.what ());
	}
    }

    skeleton->m_skin.assign (boneCount, glm::mat4x3 (1.0f));
    return skeleton;
}

const ModelSkeleton::Animation* ModelSkeleton::findAnimation (const uint32_t id) const {
    const auto match = std::ranges::find_if (m_animations, [id] (const Animation& cur) { return cur.id == id; });
    return match == m_animations.end () ? nullptr : &*match;
}

void ModelSkeleton::update (
    const std::vector<Data::Model::ImageAnimationLayerUniquePtr>& layers, const float time
) {
    if (m_posed && time == m_time) {
	return;
    }
    const double elapsed = std::max (0.0, static_cast<double> (time) - m_time);
    m_time = time;
    m_posed = true;
    m_frames.resize (layers.size (), 0.0);

    struct Active {
	const Animation* animation;
	size_t frame;
	size_t next;
	float blend;
	float weight;
	bool additive;
    };
    std::vector<Active> active;
    for (size_t index = 0; index < layers.size (); index++) {
	const auto& layer = *layers[index];
	const auto* animation = this->findAnimation (static_cast<uint32_t> (layer.animation->value->getInt ()));
	if (animation == nullptr) {
	    continue;
	}
	double& position = m_frames[index];
	position += elapsed * animation->fps * layer.rate->value->getFloat ();

	const double length = animation->frameCount;
	double frame = 0.0;
	if (length > 0.0) {
	    if (animation->mode == "single") {
		frame = std::clamp (position, 0.0, length);
	    } else {
		const double period = animation->mode == "mirror" ? length * 2.0 : length;
		frame = std::fmod (std::fmod (position, period) + period, period);
		frame = frame > length ? period - frame : frame;
	    }
	}
	const float weight = std::clamp (layer.blend->value->getFloat (), 0.0f, 1.0f);
	if (!layer.visible->value->getBool () || weight <= 0.0f) {
	    continue;
	}
	const size_t last = animation->tracks.front ().size () - 1;
	const size_t whole = std::min (static_cast<size_t> (frame), last);
	active.push_back (
	    { .animation = animation,
	      .frame = whole,
	      .next = std::min (whole + 1, last),
	      .blend = static_cast<float> (frame - static_cast<double> (whole)),
	      .weight = weight,
	      .additive = layer.additive->value->getBool () }
	);
    }

    std::vector<glm::mat4> world (m_bones.size ());
    for (size_t bone = 0; bone < m_bones.size (); bone++) {
	const Bone& cur = m_bones[bone];
	glm::mat4 local = cur.restLocal;
	for (const auto& layer : active) {
	    const Frame& from = layer.animation->tracks[bone][layer.frame];
	    const Frame& to = layer.animation->tracks[bone][layer.next];
	    const glm::mat4 sampled = glm::scale (
		glm::translate (glm::mat4 (1.0f), glm::mix (from.position, to.position, layer.blend))
		    * glm::mat4_cast (glm::slerp (from.rotation, to.rotation, layer.blend)),
		glm::mix (from.scale, to.scale, layer.blend)
	    );
	    if (layer.additive) {
		const glm::mat4 delta = glm::inverse (cur.restLocal) * sampled;
		local = local * (glm::mat4 (1.0f) + layer.weight * (delta - glm::mat4 (1.0f)));
	    } else {
		local = layer.weight >= 1.0f ? sampled : local + layer.weight * (sampled - local);
	    }
	}
	world[bone] = cur.parent >= 0 ? world[cur.parent] * local : local;
	m_skin[bone] = glm::mat4x3 (world[bone] * cur.inverseBindWorld);
    }
}
