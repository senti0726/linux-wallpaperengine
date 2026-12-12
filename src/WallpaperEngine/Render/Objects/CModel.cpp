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

using namespace WallpaperEngine::Render::Objects;

namespace {
const char* kVertexShader = R"glsl(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUV;
uniform mat4 uMVP;
out vec2 vUV;
void main() {
    vUV = aUV;
    gl_Position = uMVP * vec4(aPos, 1.0);
}
)glsl";

// generic4.frag with LIGHTING 0, REFLECTION 0 and no fog: albedo.rgb *= g_TintColor, albedo.a *=
// g_TintAlpha, CombineLighting (0, albedo.rgb) = albedo.rgb, then *= g_Brightness
const char* kFragmentShader = R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uTexture;
uniform int uHasTexture;
uniform vec4 uTint;
out vec4 FragColor;
void main() {
    vec4 albedo = uHasTexture != 0 ? texture(uTexture, vUV) : vec4(1.0);
    FragColor = albedo * uTint;
}
)glsl";

GLuint compileShader (GLenum type, const char* source) {
    GLuint shader = glCreateShader (type);
    glShaderSource (shader, 1, &source, nullptr);
    glCompileShader (shader);

    GLint status = GL_FALSE;
    glGetShaderiv (shader, GL_COMPILE_STATUS, &status);
    if (status != GL_TRUE) {
	char log[1024];
	glGetShaderInfoLog (shader, sizeof (log), nullptr, log);
	sLog.error ("CModel shader compile failed: ", log);
	glDeleteShader (shader);
	return 0;
    }
    return shader;
}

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

const DynamicValue* constant (const MaterialPass& pass, const char* name) {
    const auto it = pass.constants.find (name);
    return it != pass.constants.end () && it->second ? it->second->value.get () : nullptr;
}
} // namespace

namespace WallpaperEngine::Render::Objects {
/** one mesh of a .mdl in a perspective scene, drawn with its material's own shader */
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
	size_t indexBytes, bool wideIndices
    ) {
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

    void draw (const glm::mat4& world) {
	const Camera& camera = this->getScene ().getCamera ();
	m_world = world;
	m_viewProjection = camera.getWorldViewProjection ();
	m_mvp = m_viewProjection * m_world;
	m_mvpInverse = glm::inverse (m_mvp);
	m_normalMatrix = glm::transpose (glm::inverse (glm::mat3 (m_world)));
	m_eye = camera.getWorldEye ();

	// the scene buffer is upside down, which turns the winding over (as in CModel::render)
	glFrontFace (GL_CW);
	glCullFace (GL_BACK);
	glColorMask (true, true, true, false);
	m_pass->render ();
	glColorMask (true, true, true, true);
	glFrontFace (GL_CCW);
	glDisable (GL_CULL_FACE);
	glDisable (GL_DEPTH_TEST);
    }

    void drawShadow (const glm::mat4& matrix, GLint uMatrix, GLint uAlphaTest) const {
	const BlendingMode blending = this->getBlending ();
	if (blending != BlendingMode_Normal && blending != BlendingMode_AlphaToCoverage) {
	    return;
	}
	glUniformMatrix4fv (uMatrix, 1, GL_FALSE, glm::value_ptr (matrix));
	glUniform1i (uAlphaTest, blending == BlendingMode_AlphaToCoverage ? 1 : 0);
	glActiveTexture (GL_TEXTURE0);
	glBindTexture (GL_TEXTURE_2D, m_texture->getTextureID (0));
	glBindVertexArray (m_shadowVao);
	glDrawElements (GL_TRIANGLES, m_indexCount, m_indexType, nullptr);
    }

    [[nodiscard]] const float& getBrightness () const override { return m_one; }
    [[nodiscard]] const float& getUserAlpha () const override { return m_one; }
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

void CModel::setupPerspective () {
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
			data.data () + at + 8, vertexBytes, stride, uvOffset, mask, data.data () + indicesAt, indexBytes, wide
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
    sLog.out ("Loaded model ", m_mesh.model, " (", m_mesh.id, ") meshes=", m_parts.size (), " of ", meshes);
}

// scriptable: a model's origin, angles, scale and visible scripts never ran (3509243656's suns stood at their
// authored spots while its main script moved shared.xx1..zz4)
CModel::CModel (Wallpapers::CScene& scene, const MeshObject& mesh) :
    CObject (scene, mesh), ScriptableObject (scene, mesh), m_mesh (mesh) { }

CModel::~CModel () {
    if (m_ebo != 0) {
	glDeleteBuffers (1, &m_ebo);
    }
    if (m_vbo != 0) {
	glDeleteBuffers (1, &m_vbo);
    }
    if (m_vao != 0) {
	glDeleteVertexArrays (1, &m_vao);
    }
    if (m_program != 0) {
	glDeleteProgram (m_program);
    }
}

bool CModel::loadMesh () {
    const auto& project = this->getScene ().getScene ().project;
    const auto stream = project.assetLocator->read (m_mesh.model);
    const std::vector<char> data { std::istreambuf_iterator<char> (*stream), std::istreambuf_iterator<char> () };

    // "MDLV00nn\0", three uint32s, then the material path as a C string
    constexpr size_t markerSize = 9;
    constexpr size_t materialOffset = markerSize + 3 * sizeof (uint32_t);
    if (data.size () < materialOffset + 1 || std::strncmp (data.data (), "MDLV00", 6) != 0) {
	sLog.error ("Unsupported model file ", m_mesh.model);
	return false;
    }
    const char* materialStart = data.data () + materialOffset;
    const size_t materialLength = strnlen (materialStart, data.size () - materialOffset);
    const std::string materialPath (materialStart, materialLength);

    m_material = Data::Parsers::MaterialParser::load (project, materialPath);
    if (!m_material || m_material->passes.empty ()) {
	sLog.error ("Model ", m_mesh.model, " has no usable material ", materialPath);
	return false;
    }
    m_pass = m_material->passes.begin ()->get ();

    // the mesh block: format mask, vertex bytes, vertices, index bytes, uint16 indices. Found by
    // scanning, as the bytes between the material path and the block differ between files
    const size_t mdls = [&data] {
	for (size_t i = 0; i + 4 <= data.size (); i++) {
	    if (std::memcmp (data.data () + i, "MDLS", 4) == 0) {
		return i;
	    }
	}
	return data.size ();
    }();
    for (size_t offset = materialOffset + materialLength; offset + 12 < mdls; offset++) {
	const auto layout = meshLayout (readU32 (data, offset));
	if (!layout.has_value ()) {
	    continue;
	}
	const auto [stride, uvOffset] = *layout;
	const size_t vertexBytes = readU32 (data, offset + 4);
	const size_t verticesOffset = offset + 8;
	if (vertexBytes == 0 || vertexBytes % stride != 0 || verticesOffset + vertexBytes + 4 > mdls) {
	    continue;
	}
	const size_t indexBytes = readU32 (data, verticesOffset + vertexBytes);
	const size_t indicesOffset = verticesOffset + vertexBytes + 4;
	const size_t vertexCount = vertexBytes / stride;
	if (indexBytes == 0 || indexBytes % 6 != 0 || indicesOffset + indexBytes > mdls) {
	    continue;
	}

	std::vector<float> vertices;
	vertices.reserve (vertexCount * 5);
	for (size_t v = 0; v < vertexCount; v++) {
	    const char* vertex = data.data () + verticesOffset + v * stride;
	    float values[5];
	    std::memcpy (values, vertex, sizeof (float) * 3);
	    std::memcpy (values + 3, vertex + uvOffset, sizeof (float) * 2);
	    vertices.insert (vertices.end (), values, values + 5);
	}
	std::vector<uint16_t> indices (indexBytes / 2);
	std::memcpy (indices.data (), data.data () + indicesOffset, indexBytes);
	bool inRange = true;
	for (const uint16_t index : indices) {
	    inRange = inRange && index < vertexCount;
	}
	if (!inRange) {
	    continue;
	}

	glGenVertexArrays (1, &m_vao);
	glGenBuffers (1, &m_vbo);
	glGenBuffers (1, &m_ebo);
	glBindVertexArray (m_vao);
	glBindBuffer (GL_ARRAY_BUFFER, m_vbo);
	glBufferData (GL_ARRAY_BUFFER, static_cast<GLsizeiptr> (vertices.size () * sizeof (float)), vertices.data (), GL_STATIC_DRAW);
	glEnableVertexAttribArray (0);
	glVertexAttribPointer (0, 3, GL_FLOAT, GL_FALSE, 5 * sizeof (float), nullptr);
	glEnableVertexAttribArray (1);
	glVertexAttribPointer (1, 2, GL_FLOAT, GL_FALSE, 5 * sizeof (float), reinterpret_cast<void*> (3 * sizeof (float)));
	glBindBuffer (GL_ELEMENT_ARRAY_BUFFER, m_ebo);
	glBufferData (GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr> (indexBytes), indices.data (), GL_STATIC_DRAW);
	glBindVertexArray (0);
	m_indexCount = static_cast<GLsizei> (indices.size ());

	sLog.out (
	    "Loaded model ", m_mesh.model, " (", m_mesh.id, ") vertices=", vertexCount, " indices=", m_indexCount,
	    " material=", materialPath
	);
	return true;
    }

    sLog.error ("Could not find a mesh block in model ", m_mesh.model);
    return false;
}

void CModel::buildShader () {
    const GLuint vs = compileShader (GL_VERTEX_SHADER, kVertexShader);
    const GLuint fs = compileShader (GL_FRAGMENT_SHADER, kFragmentShader);
    if (vs != 0 && fs != 0) {
	m_program = glCreateProgram ();
	glAttachShader (m_program, vs);
	glAttachShader (m_program, fs);
	glLinkProgram (m_program);
	GLint status = GL_FALSE;
	glGetProgramiv (m_program, GL_LINK_STATUS, &status);
	if (status != GL_TRUE) {
	    sLog.error ("CModel shader link failed");
	    glDeleteProgram (m_program);
	    m_program = 0;
	}
    }
    if (vs != 0) {
	glDeleteShader (vs);
    }
    if (fs != 0) {
	glDeleteShader (fs);
    }
    if (m_program != 0) {
	m_uMVP = glGetUniformLocation (m_program, "uMVP");
	m_uTint = glGetUniformLocation (m_program, "uTint");
	m_uTexture = glGetUniformLocation (m_program, "uTexture");
	m_uHasTexture = glGetUniformLocation (m_program, "uHasTexture");
    }
}

void CModel::setup () {
    try {
	if (this->getScene ().getScene ().camera.projection.isPerspective) {
	    this->setupPerspective ();
	    return;
	}
	if (!this->loadMesh ()) {
	    return;
	}
    } catch (const std::exception& e) {
	sLog.error ("Could not load model ", m_mesh.model, ": ", e.what ());
	return;
    }
    this->buildShader ();
    if (m_program == 0) {
	return;
    }

    const auto comboOn = [this] (const char* name) {
	const auto it = m_pass->combos.find (name);
	return it != m_pass->combos.end () && it->second != 0;
    };
    // generic4's LIGHTING combo defaults to 1 when the material doesn't set it
    if (!m_pass->combos.contains ("LIGHTING") || comboOn ("LIGHTING") || comboOn ("REFLECTION")) {
	sLog.error ("Model ", m_mesh.model, " uses lighting or reflection: drawn unlit");
    }

    if (const auto texture = m_pass->textures.find (0);
	texture != m_pass->textures.end () && !texture->second.empty () && texture->second != "util/white") {
	m_texture = this->getContext ().resolveTexture (texture->second);
    }
    m_valid = true;
}

bool CModel::isTransparent () const {
    return std::ranges::none_of (m_parts, [] (const auto& part) {
	return part->getBlending () == BlendingMode_Normal || part->getBlending () == BlendingMode_AlphaToCoverage;
    });
}

void CModel::renderShadow (const glm::mat4& lightViewProjection, GLint uMatrix, GLint uAlphaTest) const {
    if (m_parts.empty () || !m_mesh.castshadow || !m_mesh.groupVisible->value->getBool ()) {
	return;
    }
    const glm::mat4 matrix = lightViewProjection * this->worldMatrix (m_mesh);
    for (const auto& part : m_parts) {
	part->drawShadow (matrix, uMatrix, uAlphaTest);
    }
}

void CModel::render () {
    if (!m_parts.empty ()) {
	if (m_mesh.groupVisible->value->getBool ()) {
	    const glm::mat4 world = this->worldMatrix (m_mesh);
	    for (const auto& part : m_parts) {
		part->draw (world);
	    }
	}
	return;
    }
    if (!m_valid || !m_mesh.groupVisible->value->getBool ()) {
	return;
    }

    // the parent chain's origin and scale, and its z turn folded into this object's z (exact while the
    // parents' scale is uniform, as 3354366708's ring groups are)
    const auto transform = this->resolveTransform (m_mesh);
    const glm::vec3 angles = m_mesh.groupAngles->value->getVec3 ();
    const float sceneWidth = getScene ().getCamera ().getWidth ();
    const float sceneHeight = getScene ().getCamera ().getHeight ();

    // scene space is centred and y-down (as CText/CParticle): the origin's y flips, the mesh's y flips
    // (WE's model space is y-up) and the x and z turns change sign with it, as for particles
    glm::mat4 model = glm::translate (
	glm::mat4 (1.0f),
	glm::vec3 (transform.origin.x - sceneWidth * 0.5f, sceneHeight * 0.5f - transform.origin.y, 0.0f)
    );
    model = glm::rotate (model, -transform.angle, glm::vec3 (0.0f, 0.0f, 1.0f));
    model = glm::rotate (model, angles.y, glm::vec3 (0.0f, 1.0f, 0.0f));
    model = glm::rotate (model, -angles.x, glm::vec3 (1.0f, 0.0f, 0.0f));
    model = glm::scale (model, transform.scale * glm::vec3 (1.0f, -1.0f, 1.0f));

    const glm::mat4 mvp = getScene ().getCamera ().getProjection () * getScene ().getCamera ().getLookAt () * model;

    const DynamicValue* color = constant (*m_pass, "color");
    const DynamicValue* alpha = constant (*m_pass, "alpha");
    const DynamicValue* brightness = constant (*m_pass, "brightness");
    const glm::vec3 tint = (color != nullptr ? color->getVec3 () : glm::vec3 (1.0f))
	* (brightness != nullptr ? brightness->getFloat () : 1.0f);
    const float tintAlpha = alpha != nullptr ? alpha->getFloat () : 1.0f;

    const bool transparent = this->getContext ().getApp ().getContext ().settings.render.transparent;
    switch (m_pass->blending) {
	case BlendingMode_Translucent:
	    glEnable (GL_BLEND);
	    glBlendFuncSeparate (
		GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, transparent ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA
	    );
	    break;
	case BlendingMode_Additive:
	    glEnable (GL_BLEND);
	    glBlendFuncSeparate (GL_SRC_ALPHA, GL_ONE, transparent ? GL_ZERO : GL_SRC_ALPHA, GL_ONE);
	    break;
	default:
	    glEnable (GL_BLEND);
	    glBlendFuncSeparate (GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);
	    break;
    }
    // the mesh's y flip turns its winding over, as for puppets (CImage: GL_CW front faces)
    if (m_pass->cullmode == CullingMode_Normal) {
	glEnable (GL_CULL_FACE);
	glCullFace (GL_BACK);
	glFrontFace (GL_CW);
    } else {
	glDisable (GL_CULL_FACE);
    }
    glDisable (GL_DEPTH_TEST);
    // the ring's own depth (hundreds of units at scale 700) would cross the ortho near/far planes
    glEnable (GL_DEPTH_CLAMP);

    glBindFramebuffer (GL_FRAMEBUFFER, getScene ().getFBO ()->getFramebuffer ());
    glViewport (0, 0, getScene ().getFBO ()->getRealWidth (), getScene ().getFBO ()->getRealHeight ());
    glUseProgram (m_program);
    glUniformMatrix4fv (m_uMVP, 1, GL_FALSE, glm::value_ptr (mvp));
    glUniform4f (m_uTint, tint.r, tint.g, tint.b, tintAlpha);
    glUniform1i (m_uHasTexture, m_texture != nullptr ? 1 : 0);
    glActiveTexture (GL_TEXTURE0);
    glBindTexture (GL_TEXTURE_2D, m_texture != nullptr ? m_texture->getTextureID (0) : 0);
    glUniform1i (m_uTexture, 0);

    glBindVertexArray (m_vao);
    glDrawElements (GL_TRIANGLES, m_indexCount, GL_UNSIGNED_SHORT, nullptr);
    glBindVertexArray (0);

    glDisable (GL_DEPTH_CLAMP);
    glDisable (GL_CULL_FACE);
    glFrontFace (GL_CCW);
}
