#include "CModel.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <optional>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "WallpaperEngine/Assets/AssetLocator.h"
#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Data/Model/UserSetting.h"
#include "WallpaperEngine/Data/Parsers/MaterialParser.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/Camera.h"
#include "WallpaperEngine/Render/Objects/CRenderable.h"
#include "WallpaperEngine/Render/Objects/Effects/CPass.h"
#include "WallpaperEngine/Render/RenderContext.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"
#include "WallpaperEngine/Scripting/ScriptEngine.h"

using namespace WallpaperEngine::Render::Objects;

namespace {
uint32_t readU32 (const std::vector<char>& data, size_t offset) {
    uint32_t value;
    std::memcpy (&value, data.data () + offset, sizeof (value));
    return value;
}

/** vertex stride and uv offset from the mesh block's format mask (as CImage's puppetVertexLayout) */
std::optional<std::pair<size_t, size_t>> meshLayout (uint32_t mask) {
    constexpr uint32_t position = 0x1, normal = 0x2, tangent = 0x4, uv = 0x8, skin = 0x01800000;

    if (mask == 0) {
	return std::make_pair<size_t, size_t> (52, 44);
    }
    if ((mask & ~(position | normal | tangent | uv | skin)) != 0 || (mask & (position | uv)) != (position | uv)
	|| ((mask & skin) != 0 && (mask & skin) != skin)) {
	return std::nullopt;
    }
    size_t stride = 12 + ((mask & normal) ? 12 : 0) + ((mask & tangent) ? 16 : 0) + ((mask & skin) ? 32 : 0);
    return std::make_pair (stride + 8, stride);
}

} // namespace

namespace WallpaperEngine::Render::Objects {
/** one mesh of a .mdl, drawn with its material's own shader */
class CModelPart final : public CRenderable {
public:
    CModelPart (Wallpapers::CScene& scene, const MeshObject& mesh, MaterialUniquePtr material) :
	CObject (scene, mesh), CRenderable (scene, mesh, *material), m_ownedMaterial (std::move (material)) { }

    ~CModelPart () override {
	m_pass.reset ();
	glDeleteBuffers (1, &m_ebo);
	glDeleteBuffers (1, &m_vbo);
	glDeleteVertexArrays (1, &m_vao);
	glDeleteVertexArrays (1, &m_shadowVao);
    }

    [[nodiscard]] BlendingMode getBlending () const { return m_material.passes.front ()->blending; }

    void upload (
	const char* vertices, size_t vertexBytes, size_t stride, size_t uvOffset, uint32_t mask, const char* indices,
	size_t indexBytes, bool wideIndices, const ModelSkeleton* skeleton
    ) {
	m_skinned = skeleton != nullptr && (mask & 0x01800000) == 0x01800000;
	if (!m_material.passes.front ()->textures.empty ()) {
	    this->detectTexture ();
	}
	if (m_texture == nullptr) {
	    m_texture = this->getContext ().resolveTexture ("util/white");
	}
	this->CRenderable::setup ();

	auto& material = *m_ownedMaterial->passes.front ();
	if (material.cullmode == CullingMode_Unknown) {
	    material.cullmode = CullingMode_Normal;
	}
	if (m_skinned) {
	    material.combos.insert_or_assign ("SKINNING", 1);
	    material.combos.insert_or_assign ("BONECOUNT", static_cast<int> (skeleton->getBones ().size ()));
	}
	// scene fog, unless the material opts out with its FOG combo. Params as common_fog.h reads them:
	// start, length, density at the start, density gained by the end
	const auto& scene = this->getScene ().getScene ();
	const auto fog = [&] (const SceneData::Fog& from, const char* combo, glm::vec3& color, glm::vec4& params) {
	    const auto own = material.combos.find ("FOG");
	    if (!from.enabled->value->getBool () || (own != material.combos.end () && own->second == 0)) {
		return false;
	    }
	    material.combos.insert_or_assign (combo, 1);
	    const float start = from.start->value->getFloat ();
	    const float density = from.startDensity->value->getFloat ();
	    color = from.color->value->getVec3 ();
	    params = { start, from.end->value->getFloat () - start, density, from.endDensity->value->getFloat () - density };
	    return true;
	};
	const bool distance = fog (scene.fogDistance, "FOG_DIST", m_fogDistanceColor, m_fogDistanceParams);
	const bool height = fog (scene.fogHeight, "FOG_HEIGHT", m_fogHeightColor, m_fogHeightParams);

	m_pass = std::make_unique<Effects::CPass> (
	    *this, std::make_shared<FBOProvider> (this), *m_material.passes.front (), std::nullopt, std::nullopt,
	    std::nullopt
	);
	m_pass->setDestination (this->getScene ().getFBO ());
	m_pass->setInput (m_texture);
	m_pass->setBlendingMode (m_material.passes.front ()->blending);
	m_pass->setModelMatrix (&m_world);
	m_pass->setViewProjectionMatrix (&m_viewProjection);
	m_pass->setModelViewProjectionMatrix (&m_mvp);
	m_pass->setModelViewProjectionMatrixInverse (&m_mvpInverse);
	m_pass->addUniform ("g_NormalModelMatrix", &m_normalMatrix);
	m_pass->addUniform ("g_EyePosition", &m_eye);
	if (m_skinned) {
	    m_pass->addUniform (
		"g_Bones", skeleton->getBones ().data (), static_cast<int> (skeleton->getBones ().size ())
	    );
	}
	if (distance) {
	    m_pass->addUniform ("g_FogDistanceColor", &m_fogDistanceColor);
	    m_pass->addUniform ("g_FogDistanceParams", &m_fogDistanceParams);
	}
	if (height) {
	    m_pass->addUniform ("g_FogHeightColor", &m_fogHeightColor);
	    m_pass->addUniform ("g_FogHeightParams", &m_fogHeightParams);
	}

	GLint previous = 0;
	glGetIntegerv (GL_VERTEX_ARRAY_BINDING, &previous);
	glGenVertexArrays (1, &m_vao);
	glGenBuffers (1, &m_vbo);
	glGenBuffers (1, &m_ebo);
	glBindVertexArray (m_vao);
	glBindBuffer (GL_ARRAY_BUFFER, m_vbo);
	glBufferData (GL_ARRAY_BUFFER, static_cast<GLsizeiptr> (vertexBytes), vertices, GL_STATIC_DRAW);
	glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, m_ebo);
	glBufferData (GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr> (indexBytes), indices, GL_STATIC_DRAW);
	m_indexType = wideIndices ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
	m_indexCount = static_cast<GLsizei> (indexBytes / (wideIndices ? 4 : 2));

	const auto attribute = [&] (const char* name, GLint size, size_t offset) {
	    const GLint location = glGetAttribLocation (m_pass->getProgramID (), name);
	    if (location >= 0) {
		glEnableVertexAttribArray (location);
		glVertexAttribPointer (
		    location, size, GL_FLOAT, GL_FALSE, static_cast<GLsizei> (stride), reinterpret_cast<void*> (offset)
		);
	    }
	};
	attribute ("a_Position", 3, 0);
	attribute ("a_TexCoord", 2, uvOffset);
	if (mask == 0 || (mask & 0x2) != 0) {
	    attribute ("a_Normal", 3, 12);
	}
	if ((mask & 0x6) == 0x6) {
	    attribute ("a_Tangent4", 4, 24);
	}
	// four u32 bone indices and four weights, right before the uv
	const auto boneIndices = [&] (GLint location) {
	    glEnableVertexAttribArray (location);
	    glVertexAttribIPointer (
		location, 4, GL_UNSIGNED_INT, static_cast<GLsizei> (stride), reinterpret_cast<void*> (uvOffset - 32)
	    );
	};
	if (m_skinned) {
	    if (const GLint at = glGetAttribLocation (m_pass->getProgramID (), "a_BlendIndices"); at >= 0) {
		boneIndices (at);
	    }
	    attribute ("a_BlendWeights", 4, uvOffset - 16);
	}

	// the same mesh for the shadow map, at fixed locations
	glGenVertexArrays (1, &m_shadowVao);
	glBindVertexArray (m_shadowVao);
	glBindBuffer (GL_ARRAY_BUFFER, m_vbo);
	glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, m_ebo);
	glEnableVertexAttribArray (0);
	glVertexAttribPointer (0, 3, GL_FLOAT, GL_FALSE, static_cast<GLsizei> (stride), nullptr);
	glEnableVertexAttribArray (1);
	glVertexAttribPointer (
	    1, 2, GL_FLOAT, GL_FALSE, static_cast<GLsizei> (stride), reinterpret_cast<void*> (uvOffset)
	);
	if (m_skinned) {
	    boneIndices (2);
	    glEnableVertexAttribArray (3);
	    glVertexAttribPointer (
		3, 4, GL_FLOAT, GL_FALSE, static_cast<GLsizei> (stride), reinterpret_cast<void*> (uvOffset - 16)
	    );
	}
	glBindVertexArray (previous);

	m_pass->setGeometryCallback (
	    [this] () {
		glGetIntegerv (GL_VERTEX_ARRAY_BINDING, &m_previousVao);
		glBindVertexArray (m_vao);
	    },
	    [this] () { glDrawElements (GL_TRIANGLES, m_indexCount, m_indexType, nullptr); },
	    [this] () { glBindVertexArray (m_previousVao); }
	);
    }

    void draw (const glm::mat4& world, const bool perspective) {
	const Camera& camera = this->getScene ().getCamera ();
	const bool flat = camera.isOrthogonal ();
	m_world = world;
	if (flat) {
	    // from WE's scene space (y up, from the corner) to the fork's flat one (y down, centred)
	    const glm::vec3 centre { camera.getWidth () / 2.0f, camera.getHeight () / 2.0f, 0.0f };
	    const glm::mat4 toFlat = glm::translate (glm::scale (glm::mat4 (1.0f), { 1.0f, -1.0f, 1.0f }), -centre);
	    const auto [viewProjection, eye] = perspective ? camera.getOverridePerspective () : camera.getFlat ();
	    m_viewProjection = viewProjection * toFlat;
	    m_eye = eye * glm::vec3 (1.0f, -1.0f, 1.0f) + centre;
	} else {
	    m_viewProjection = camera.getWorldViewProjection ();
	    m_eye = camera.getWorldEye ();
	}
	m_mvp = m_viewProjection * m_world;
	m_mvpInverse = glm::inverse (m_mvp);
	// WE 2.9.23 FUN_14033c320: the model matrix with every axis at length 1, not the inverse transpose.
	// chroma4 and foliage4 don't normalise the result, so its scale shows in their ambient light
	for (int i = 0; i < 3; i++) {
	    const glm::vec3 axis (m_world[i]);
	    const float length = glm::length (axis);
	    m_normalMatrix[i] = length > 0.0f ? axis / length : axis;
	}

	// the scene buffer is upside down, which turns the winding over (as in CModel::render)
	glFrontFace (GL_CW);
	glCullFace (GL_BACK);
	// a transparent overlay needs the coverage too (as in CImage::render)
	glColorMask (true, true, true, this->getScene ().getContext ().getApp ().getContext ().settings.render.transparent);
	if (flat) {
	    // a layer at z 0 already sits outside the flat camera's near plane
	    glEnable (GL_DEPTH_CLAMP);
	}
	m_pass->render ();
	glDisable (GL_DEPTH_CLAMP);
	glColorMask (true, true, true, true);
	glFrontFace (GL_CCW);
	glDisable (GL_CULL_FACE);
	glDisable (GL_DEPTH_TEST);
    }

    void drawShadow (const glm::mat4& matrix, GLint uMatrix, GLint uAlphaTest, GLint uSkinned) const {
	const BlendingMode blending = this->getBlending ();
	if (blending != BlendingMode_Normal && blending != BlendingMode_AlphaToCoverage) {
	    return;
	}
	glUniformMatrix4fv (uMatrix, 1, GL_FALSE, glm::value_ptr (matrix));
	glUniform1i (uAlphaTest, blending == BlendingMode_AlphaToCoverage ? 1 : 0);
	glUniform1i (uSkinned, m_skinned ? 1 : 0);
	glActiveTexture (GL_TEXTURE0);
	glBindTexture (GL_TEXTURE_2D, m_texture->getTextureID (0));
	glBindVertexArray (m_shadowVao);
	glDrawElements (GL_TRIANGLES, m_indexCount, m_indexType, nullptr);
    }

    [[nodiscard]] const float& getAlpha () const override { return m_one; }
    [[nodiscard]] const glm::vec3& getColor () const override { return m_white; }
    [[nodiscard]] const glm::vec4& getColor4 () const override { return m_white4; }
    [[nodiscard]] const glm::vec3& getCompositeColor () const override { return m_white; }

private:
    MaterialUniquePtr m_ownedMaterial;
    std::unique_ptr<Effects::CPass> m_pass;
    glm::mat4 m_world = glm::mat4 (1.0f);
    glm::mat4 m_viewProjection = glm::mat4 (1.0f);
    glm::mat4 m_mvp = glm::mat4 (1.0f);
    glm::mat4 m_mvpInverse = glm::mat4 (1.0f);
    glm::mat3 m_normalMatrix = glm::mat3 (1.0f);
    glm::vec3 m_eye = glm::vec3 (0.0f);
    glm::vec3 m_fogDistanceColor = glm::vec3 (0.0f);
    glm::vec4 m_fogDistanceParams = glm::vec4 (0.0f);
    glm::vec3 m_fogHeightColor = glm::vec3 (0.0f);
    glm::vec4 m_fogHeightParams = glm::vec4 (0.0f);
    float m_one = 1.0f;
    bool m_skinned = false;
    glm::vec3 m_white = glm::vec3 (1.0f);
    glm::vec4 m_white4 = glm::vec4 (1.0f);
    GLuint m_vao = 0;
    GLuint m_shadowVao = 0;
    GLuint m_vbo = 0;
    GLuint m_ebo = 0;
    GLint m_previousVao = 0;
    GLsizei m_indexCount = 0;
    GLenum m_indexType = GL_UNSIGNED_SHORT;
};
} // namespace WallpaperEngine::Render::Objects

void CModel::loadMeshes () {
    const auto& project = this->getScene ().getScene ().project;
    const auto stream = project.assetLocator->read (m_mesh.model);
    const std::vector<char> data { std::istreambuf_iterator<char> (*stream), std::istreambuf_iterator<char> () };

    // "MDLV00nn\0", three uint32s (the third is the mesh count), then per mesh: the material path as a C string,
    // a uint32 (1 = 32-bit indices), bounds in newer versions, format mask, vertex bytes, vertices, index bytes,
    // indices, and a few zero bytes before the next one
    size_t offset = 9 + 3 * sizeof (uint32_t);
    if (data.size () < offset + 1 || std::strncmp (data.data (), "MDLV00", 6) != 0) {
	sLog.error ("Unsupported model file ", m_mesh.model);
	return;
    }
    const uint32_t meshes = readU32 (data, 9 + 2 * sizeof (uint32_t));
    m_skeleton = ModelSkeleton::load (data, offset, m_mesh.model);
    // no layers and no stored rest pose = the bind pose the vertices are already in
    if (m_skeleton) {
	m_skeleton->update (m_mesh.animationLayers, this->getScene ().getTime ());
	if (std::ranges::all_of (m_skeleton->getBones (), [] (const glm::mat4x3& bone) {
		return glm::all (glm::lessThan (glm::abs (bone[0] - glm::vec3 (1, 0, 0)), glm::vec3 (1e-4f)))
		    && glm::all (glm::lessThan (glm::abs (bone[1] - glm::vec3 (0, 1, 0)), glm::vec3 (1e-4f)))
		    && glm::all (glm::lessThan (glm::abs (bone[2] - glm::vec3 (0, 0, 1)), glm::vec3 (1e-4f)))
		    && glm::all (glm::lessThan (glm::abs (bone[3]), glm::vec3 (1e-3f)));
	    })
	    && m_mesh.animationLayers.empty ()) {
	    m_skeleton.reset ();
	}
    }
    for (uint32_t mesh = 0; mesh < meshes; mesh++) {
	for (int skipped = 0; skipped < 16 && offset < data.size () && data[offset] == '\0'; skipped++) {
	    offset++;
	}
	const std::string materialPath (data.data () + offset, strnlen (data.data () + offset, data.size () - offset));
	offset += materialPath.size () + 1;
	if (materialPath.empty () || offset + 4 > data.size ()) {
	    break;
	}
	const bool wide = readU32 (data, offset) == 1;
	const size_t indexSize = wide ? 4 : 2;

	bool found = false;
	for (size_t at = offset + 4; at < offset + 64 && at + 12 < data.size (); at++) {
	    const uint32_t mask = readU32 (data, at);
	    const auto layout = meshLayout (mask);
	    // mask 0 (an old fixed layout) can't be told from the zero bytes around the block here
	    if (mask == 0 || !layout.has_value ()) {
		continue;
	    }
	    const auto [stride, uvOffset] = *layout;
	    const size_t vertexBytes = readU32 (data, at + 4);
	    const size_t indicesAt = at + 8 + vertexBytes + 4;
	    if (vertexBytes == 0 || vertexBytes % stride != 0 || indicesAt > data.size ()) {
		continue;
	    }
	    const size_t indexBytes = readU32 (data, indicesAt - 4);
	    if (indexBytes == 0 || indexBytes % (3 * indexSize) != 0 || indicesAt + indexBytes > data.size ()) {
		continue;
	    }
	    found = true;
	    try {
		auto material = Data::Parsers::MaterialParser::load (project, materialPath);
		if (material && !material->passes.empty ()) {
		    auto part = std::make_unique<CModelPart> (this->getScene (), m_mesh, std::move (material));
		    part->upload (
			data.data () + at + 8, vertexBytes, stride, uvOffset, mask, data.data () + indicesAt, indexBytes, wide,
			m_skeleton.get ()
		    );
		    m_parts.push_back (std::move (part));
		}
	    } catch (const std::exception& e) {
		sLog.error ("Model ", m_mesh.model, " mesh ", mesh, " (", materialPath, "): ", e.what ());
	    }
	    offset = indicesAt + indexBytes;
	    break;
	}
	if (!found) {
	    sLog.error ("Could not find mesh ", mesh, " of ", meshes, " in model ", m_mesh.model);
	    break;
	}
    }
    sLog.out ("Loaded model ", m_mesh.model, " (", m_mesh.id, ") meshes=", m_parts.size (), " of ", meshes, " bones=",
	m_skeleton ? m_skeleton->getBones ().size () : 0, " animations=", m_skeleton ? m_skeleton->getAnimationCount () : 0
    );
}

// scriptable: a model's origin, angles, scale and visible scripts never ran (3509243656's suns stood at their
// authored spots while its main script moved shared.xx1..zz4)
CModel::CModel (Wallpapers::CScene& scene, const MeshObject& mesh) :
    CObject (scene, mesh), ScriptableObject (scene, mesh), m_mesh (mesh) {
    // 3706286085 drives its run cycle's speed and weight from scripts
    for (std::size_t index = 0; index < mesh.animationLayers.size (); index++) {
	const auto& layer = *mesh.animationLayers[index];
	const std::string prefix = "animationlayers[" + std::to_string (index) + "].";
	for (const auto& [name, setting] : { std::pair { "rate", &layer.rate }, std::pair { "blend", &layer.blend },
					     std::pair { "visible", &layer.visible } }) {
	    if ((*setting)->value->getScriptSource ().has_value () || (*setting)->value->getAnimation ().has_value ()) {
		this->registerProperty (prefix + name, *(*setting)->value);
	    }
	}
    }
}

CModel::~CModel () = default;

void CModel::setup () {
    try {
	this->loadMeshes ();
    } catch (const std::exception& e) {
	sLog.error ("Could not load model ", m_mesh.model, ": ", e.what ());
    }
}

bool CModel::isTransparent () const {
    return std::ranges::none_of (m_parts, [] (const auto& part) {
	return part->getBlending () == BlendingMode_Normal || part->getBlending () == BlendingMode_AlphaToCoverage;
    });
}

void CModel::updateSkeleton () const {
    if (m_skeleton) {
	m_skeleton->update (m_mesh.animationLayers, this->getScene ().getTime ());
	for (auto& event : m_skeleton->takeEvents ()) {
	    this->getScene ().getScriptEngine ().queueAnimationEvent (this->getId (), std::move (event));
	}
    }
}

std::optional<glm::mat4> CModel::attachmentPoint (const std::string& name) const {
    if (m_skeleton == nullptr) {
	return std::nullopt;
    }
    this->updateSkeleton ();
    return m_skeleton->getAttachment (name);
}

uint32_t CModel::layerAnimation (const size_t index) const {
    return static_cast<uint32_t> (m_mesh.animationLayers[index]->animation->value->getInt ());
}

uint32_t CModel::getPuppetLayerFrameCount (const size_t index) const {
    return m_skeleton && index < this->getPuppetLayerCount () ? m_skeleton->getFrameCount (this->layerAnimation (index)) : 0;
}

float CModel::getPuppetLayerFrame (const size_t index) const {
    return m_skeleton && index < this->getPuppetLayerCount ()
	? static_cast<float> (m_skeleton->getFrame (index, this->layerAnimation (index)))
	: 0.0f;
}

bool CModel::isPuppetLayerPlaying (const size_t index) const {
    return m_skeleton && index < this->getPuppetLayerCount () && m_skeleton->isPlaying (index);
}

void CModel::setPuppetLayerFrame (const size_t index, const float frame) {
    if (m_skeleton && index < this->getPuppetLayerCount ()) {
	m_skeleton->setFrame (index, frame);
    }
}

void CModel::playPuppetLayer (const size_t index) {
    if (m_skeleton && index < this->getPuppetLayerCount ()) {
	m_skeleton->play (index);
    }
}

void CModel::pausePuppetLayer (const size_t index) {
    if (m_skeleton && index < this->getPuppetLayerCount ()) {
	m_skeleton->pause (index);
    }
}

void CModel::stopPuppetLayer (const size_t index) {
    if (m_skeleton && index < this->getPuppetLayerCount ()) {
	m_skeleton->stop (index);
    }
}

void CModel::renderShadow (
    const glm::mat4& lightViewProjection, GLint uMatrix, GLint uAlphaTest, GLint uSkinned, GLint uBones
) const {
    if (m_parts.empty () || !m_mesh.castshadow || !m_mesh.groupVisible->value->getBool ()) {
	return;
    }
    const glm::mat4 matrix = lightViewProjection * this->worldMatrix (m_mesh);
    if (m_skeleton) {
	this->updateSkeleton ();
	// as rows: 256 bones of mat4x3 would be past the uniform limit
	std::vector<glm::mat3x4> rows;
	rows.reserve (m_skeleton->getBones ().size ());
	for (const auto& bone : m_skeleton->getBones ()) {
	    rows.push_back (glm::transpose (bone));
	}
	glUniform4fv (uBones, static_cast<GLsizei> (rows.size () * 3), glm::value_ptr (rows.front ()));
    }
    for (const auto& part : m_parts) {
	part->drawShadow (matrix, uMatrix, uAlphaTest, uSkinned);
    }
}

void CModel::render () {
    if (m_parts.empty () || !m_mesh.groupVisible->value->getBool ()) {
	return;
    }
    const glm::mat4 world = this->worldMatrix (m_mesh);
    this->updateSkeleton ();
    // solid parts first, then the blended ones, as WE does: a blended part writes no depth, so 3047596375's black body
    // only covers its white outline shell when it is drawn after it
    for (const bool solid : { true, false }) {
	for (const auto& part : m_parts) {
	    const BlendingMode blending = part->getBlending ();
	    if ((blending == BlendingMode_Normal || blending == BlendingMode_AlphaToCoverage) == solid) {
		part->draw (world, m_mesh.perspective);
	    }
	}
    }
}
