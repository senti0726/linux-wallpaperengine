#include "ModelSkeleton.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <string_view>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <nlohmann/json.hpp>

#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/UserSetting.h"
#include "WallpaperEngine/Logging/Log.h"

using namespace WallpaperEngine::Data::Model;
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

} // namespace

/**
 * The events in the metadata after an animation's tracks: a count, then per event its time in seconds and a JSON text
 * {"frame":31,"name":"Look Left"}, not sorted. What stands before the count depends on the file's version, so find the
 * first text and step back over its time and the count
 */
std::vector<AnimationEvent> WallpaperEngine::Render::Objects::readAnimationEvents (
    const std::vector<char>& data, const size_t from, const size_t to
) {
    std::vector<AnimationEvent> events;
    const size_t end = std::min (to, data.size ());
    if (from >= end) {
	return events;
    }
    const std::string_view span (data.data () + from, end - from);
    const size_t first = span.find ("{\"");
    if (first == std::string_view::npos || first < sizeof (uint32_t) + sizeof (float)) {
	return events;
    }
    try {
	Reader in (data, from + first - sizeof (uint32_t) - sizeof (float));
	const auto count = in.read<uint32_t> ();
	for (uint32_t index = 0; index < count && in.cursor < to; index++) {
	    in.read<float> ();
	    const auto event = nlohmann::json::parse (in.string ());
	    events.push_back ({ .frame = event.at ("frame").get<float> (), .name = event.at ("name").get<std::string> () });
	}
    } catch (const std::exception& e) {
	sLog.error ("Animation events did not parse: ", e.what ());
    }
    std::ranges::stable_sort (events, {}, &AnimationEvent::frame);
    return events;
}

namespace {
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

    // attachment points stand before the animations: u32 section end, u16 count, then per point u16 bone, name,
    // 4x4 matrix in the bone's space (the same section as a puppet's, see CImage::loadPuppetAnimationData)
    if (const size_t mdat = view.substr (0, mdla).find ("MDAT000", bonesEnd); mdat != std::string_view::npos) {
	try {
	    Reader in (data, mdat + MARKER_SIZE);
	    in.read<uint32_t> ();
	    const auto points = in.read<uint16_t> ();
	    for (uint16_t index = 0; index < points; index++) {
		const auto bone = in.read<uint16_t> ();
		const auto point = in.string ();
		glm::mat4 local;
		in.bytes (glm::value_ptr (local), sizeof (float) * 16);
		if (bone < boneCount) {
		    skeleton->m_attachments[point] = { bone, local };
		}
	    }
	} catch (const std::exception& e) {
	    sLog.error ("Attachment points of model ", name, " did not parse: ", e.what ());
	}
    }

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
	    const auto readLastEvents = [&] (const size_t from, const size_t to) {
		if (!skeleton->m_animations.empty () && to > from) {
		    skeleton->m_animations.back ().events = readAnimationEvents (data, from, to);
		}
	    };
	    for (uint32_t index = 0; index < count; index++) {
		const size_t metadata = at;
		// version-dependent metadata sits between records: step to the next byte where a whole one parses
		for (;; at++) {
		    if (at >= sectionEnd) {
			throw std::runtime_error ("could not find animation " + std::to_string (index));
		    }
		    try {
			auto animation = readRecord (at);
			readLastEvents (metadata, at);
			skeleton->m_animations.push_back (std::move (animation));
			at = in.cursor;
			break;
		    } catch (const std::exception&) {
			if (index == 0) {
			    throw;
			}
		    }
		}
	    }
	    readLastEvents (at, sectionEnd);
	} catch (const std::exception& e) {
	    sLog.error ("Animations of model ", name, ": ", e.what ());
	}
    }

    skeleton->m_skin.assign (boneCount, glm::mat4x3 (1.0f));
    return skeleton;
}

std::optional<glm::mat4> ModelSkeleton::getAttachment (const std::string& name) const {
    const auto match = m_attachments.find (name);
    if (match == m_attachments.end () || match->second.first >= m_world.size ()) {
	return std::nullopt;
    }
    return m_world[match->second.first] * match->second.second;
}

const ModelSkeleton::Animation* ModelSkeleton::findAnimation (const uint32_t id) const {
    const auto match = std::ranges::find_if (m_animations, [id] (const Animation& cur) { return cur.id == id; });
    return match == m_animations.end () ? nullptr : &*match;
}

double ModelSkeleton::Animation::fold (const double position) const {
    const double length = this->frameCount;
    if (length <= 0.0) {
	return 0.0;
    }
    if (this->mode == "single") {
	return std::clamp (position, 0.0, length);
    }
    const double period = this->mode == "mirror" ? length * 2.0 : length;
    const double frame = std::fmod (std::fmod (position, period) + period, period);
    return frame > length ? period - frame : frame;
}

ModelSkeleton::Clock& ModelSkeleton::clock (const size_t layer) {
    if (layer >= m_clocks.size ()) {
	m_clocks.resize (layer + 1);
    }
    return m_clocks[layer];
}

uint32_t ModelSkeleton::getFrameCount (const uint32_t id) const {
    const auto* animation = this->findAnimation (id);
    return animation == nullptr ? 0 : animation->frameCount;
}

double ModelSkeleton::getFrame (const size_t layer, const uint32_t id) const {
    const auto* animation = this->findAnimation (id);
    return animation == nullptr || layer >= m_clocks.size () ? 0.0 : animation->fold (m_clocks[layer].frame);
}

bool ModelSkeleton::isPlaying (const size_t layer) const { return layer >= m_clocks.size () || m_clocks[layer].playing; }

void ModelSkeleton::setFrame (const size_t layer, const double frame) {
    auto& clock = this->clock (layer);
    clock.frame = clock.ticked = frame;
}

void ModelSkeleton::play (const size_t layer) {
    auto& clock = this->clock (layer);
    if (clock.ended) {
	clock.frame = clock.ticked = 0.0;
    }
    clock.ended = false;
    clock.playing = true;
}

void ModelSkeleton::pause (const size_t layer) { this->clock (layer).playing = false; }

void ModelSkeleton::stop (const size_t layer) { this->clock (layer) = { .playing = false }; }

void ModelSkeleton::update (
    const std::vector<Data::Model::ImageAnimationLayerUniquePtr>& layers, const double time
) {
    if (m_posed && time == m_time) {
	return;
    }
    // a model made mid-run starts its animations now, not a whole uptime in
    const double elapsed = m_posed ? std::max (0.0, time - m_time) : 0.0;
    m_time = time;
    m_posed = true;
    m_clocks.resize (layers.size ());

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
	Clock& clock = m_clocks[index];
	const double length = animation->frameCount;
	const bool single = animation->mode == "single";
	bool ended = false;
	if (clock.playing) {
	    const double step = elapsed * animation->fps * layer.rate->value->getFloat ();
	    clock.frame += step;
	    if (single && length > 0.0 && (step < 0.0 ? clock.frame <= 0.0 : step > 0.0 && clock.frame >= length)) {
		clock.frame = step < 0.0 ? 0.0 : length;
		clock.playing = false;
		clock.ended = ended = true;
	    }
	}
	const double before = std::exchange (clock.ticked, clock.frame);
	// at blend 0 too, but not from a hidden layer (measured in 2.9.23)
	if (!animation->events.empty () && layer.visible->value->getBool ()) {
	    const auto mode = single ? TimelineAnimation::Single
		: animation->mode == "mirror" ? TimelineAnimation::Mirror : TimelineAnimation::Loop;
	    std::ranges::move (
		crossedEvents (animation->events, before, clock.frame, length, mode, ended), std::back_inserter (m_passed)
	    );
	}

	const double frame = animation->fold (clock.frame);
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

    auto& world = m_world;
    world.resize (m_bones.size ());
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
