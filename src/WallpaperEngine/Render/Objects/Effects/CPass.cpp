#include "CPass.h"
#include "WallpaperEngine/Render/ShadowMap.h"
#include <sstream>
#include <utility>

#include "WallpaperEngine/Render/Helpers/ContextAware.h"

#include "WallpaperEngine/Data/Model/Effect.h"
#include "WallpaperEngine/Data/Model/Material.h"

#include "WallpaperEngine/Render/CFBO.h"
#include "WallpaperEngine/Render/Objects/CImage.h"

#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariable.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariableFloat.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariableInteger.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariableVector2.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariableVector3.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariableVector4.h"

#include "WallpaperEngine/Logging/Log.h"

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Render::Objects;

using namespace WallpaperEngine::Render::Shaders::Variables;
using namespace WallpaperEngine::Render::Objects::Effects;

extern float g_Time;
extern float g_Frametime;
extern float g_Daytime;

const TextureMap DEFAULT_BINDS = {};
const ImageEffectPassOverride DEFAULT_OVERRIDE = {};
const glm::mat4 IDENTITY (1.0f);

namespace {
std::string textureSizeLabel (const std::shared_ptr<const TextureProvider>& texture) {
    if (texture == nullptr) {
	return "<null>";
    }

    return std::to_string (texture->getRealWidth ()) + "x" + std::to_string (texture->getRealHeight ());
}
}

CPass::CPass (
    CRenderable& renderable, std::shared_ptr<const FBOProvider> fboProvider, const MaterialPass& pass,
    std::optional<std::reference_wrapper<const ImageEffectPassOverride>> override,
    std::optional<std::reference_wrapper<const TextureMap>> binds,
    std::optional<std::reference_wrapper<std::string>> target
) :
    Helpers::ContextAware (renderable), m_renderable (renderable), m_fboProvider (std::move (fboProvider)),
    m_pass (pass), m_binds (binds.has_value () ? binds.value ().get () : DEFAULT_BINDS),
    m_override (override.has_value () ? override.value ().get () : DEFAULT_OVERRIDE), m_target (target),
    m_blendingmode (pass.blending), m_vao (GL_NONE) {
    this->setLayerMatrices (&IDENTITY, &IDENTITY, &IDENTITY);
    this->setupShaders ();
    glGenVertexArrays (1, &m_vao);
}

CPass::~CPass () {
    glDeleteVertexArrays (1, &m_vao);
    this->m_vao = GL_NONE;

    // destroy shader programs
    if (!glIsProgram (this->m_programID)) {
	return; // program already invalid or deleted
    }

    GLint shaderCount = 0;
    glGetProgramiv (this->m_programID, GL_ATTACHED_SHADERS, &shaderCount);

    if (shaderCount > 0) {
	std::vector<GLuint> attachedShaders (shaderCount);
	glGetAttachedShaders (this->m_programID, shaderCount, nullptr, attachedShaders.data ());

	for (GLuint s : attachedShaders) {
	    if (glIsShader (s)) {
		glDeleteShader (s);
	    }
	}
    }

    glDeleteProgram (this->m_programID);
    this->m_programID = 0;
}

std::shared_ptr<const TextureProvider> CPass::resolveTexture (
    std::shared_ptr<const TextureProvider> expected, int index, std::shared_ptr<const TextureProvider> previous
) {
    if (expected == nullptr) {
	if (const auto it = this->m_fbos.find (index); it != this->m_fbos.end ()) {
	    expected = it->second;
	}
    }

    // first check in the binds and replace it if necessary
    const auto it = this->m_binds.find (index);

    if (it == this->m_binds.end ()) {
	return expected;
    }

    // a bind named "previous" is just another way of telling it to use whatever texture there was already
    if (it->second == "previous") {
	return this->m_previousInput ?: (previous ?: expected);
    }

    // the bind actually has a name, search the FBO in the effect and return it
    return this->resolveFBO (it->second);
}

std::shared_ptr<const CFBO> CPass::resolveFBO (const std::string& name) const {
    auto fbo = this->m_fboProvider->find (name);

    if (fbo == nullptr && name == "_rt_MipMappedFrameBuffer") {
	return this->m_renderable.getScene ().ensureMipMappedFrameBuffer ();
    }

    if (fbo == nullptr) {
	sLog.exception ("Tried to resolve and FBO without any luck: ", name);
    }

    return fbo;
}

void CPass::setupRenderFramebuffer () const {
    // set the framebuffer we're drawing to
    glBindFramebuffer (GL_FRAMEBUFFER, this->m_drawTo->getFramebuffer ());

    // set proper viewport based on what we're drawing to
    glViewport (0, 0, this->m_drawTo->getRealWidth (), this->m_drawTo->getRealHeight ());

    // a transparent overlay's scene buffer is what the compositor blends over the video, so what lands in it
    // must be premultiplied: colour as usual, but coverage builds up as 1 - (1 - a)(1 - a') instead of a * a,
    // and additive light adds colour without covering anything. Only the scene buffer: the objects' own
    // buffers keep the alpha their effects expect
    const bool premultiplied = this->getContext ().getApp ().getContext ().settings.render.transparent
	&& this->m_drawTo->getName () == "_rt_FullFrameBuffer";

    // set texture blending
    switch (this->getBlendingMode ()) {
	case BlendingMode_Translucent:
	    glEnable (GL_BLEND);
	    if (premultiplied) {
		glBlendFuncSeparate (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	    } else {
		glBlendFuncSeparate (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	    }
	    break;
	case BlendingMode_Additive:
	    glEnable (GL_BLEND);
	    if (premultiplied) {
		glBlendFuncSeparate (GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
	    } else {
		glBlendFuncSeparate (GL_SRC_ALPHA, GL_ONE, GL_SRC_ALPHA, GL_ONE);
	    }
	    break;
	case BlendingMode_Normal:
	case BlendingMode_AlphaToCoverage:
	    glEnable (GL_BLEND);
	    glBlendFuncSeparate (GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);
	    break;
	default:
	    glDisable (GL_BLEND);
	    break;
    }

    const MaterialPass& depth = this->m_depthSource != nullptr ? *this->m_depthSource : this->m_pass;

    switch (depth.depthtest) {
	case DepthtestMode_Enabled:
	    glEnable (GL_DEPTH_TEST);
	    glDepthFunc (GL_LEQUAL);
	    break;
	case DepthtestMode_Disabled:
	default:
	    glDisable (GL_DEPTH_TEST);
	    break;
    }

    switch (this->m_pass.cullmode) {
	case CullingMode_Normal:
	    glEnable (GL_CULL_FACE);
	    break;

	case CullingMode_Disable:
	default:
	    glDisable (GL_CULL_FACE);
	    break;
    }

    switch (depth.depthwrite) {
	case DepthwriteMode_Enabled:
	    // WE's renderer never writes depth for a blended draw, whatever the material says: 3453730450's faded-out
	    // layers would cut the arrow drawn after them
	    glDepthMask (
		this->m_blendingmode == BlendingMode_Normal || this->m_blendingmode == BlendingMode_AlphaToCoverage
	    );
	    break;

	case DepthwriteMode_Disabled:
	default:
	    glDepthMask (false);
	    break;
    }
}

void CPass::setupRenderTexture () {
    // use the shader we have registered
    glUseProgram (this->m_programID);

    auto texture0 = this->resolveTexture0 ();
    const auto animation = this->resolveTextureAnimationState (texture0);

    this->bindTextureUnit (0, texture0, animation.currentTexture);
    this->bindTextureOverrides (animation.currentTexture, texture0);

    if (texture0 != nullptr) {
	this->m_texture0Resolution = *texture0->getResolution ();
    }
    if (this->m_hasTexture0ResolutionOverride) {
	this->m_texture0Resolution = this->m_texture0ResolutionOverride;
    }

    // used in animations when one of the frames is vertical instead of horizontal
    // rotation with translation = origin and end of the image to display
    if (this->g_Texture0Rotation != -1) {
	glUniform4f (
	    this->g_Texture0Rotation, animation.rotation.x, animation.rotation.y, animation.rotation.z,
	    animation.rotation.w
	);
    }
    // this actually picks the origin point of the image from the atlast
    if (this->g_Texture0Translation != -1) {
	glUniform2f (this->g_Texture0Translation, animation.translation.x, animation.translation.y);
    }
}

std::shared_ptr<const TextureProvider> CPass::resolveTexture0 () {
    auto texture0 = this->resolveTexture (this->m_input, 0, this->m_input);
    const auto it = this->m_textures.find (0);

    if (it == this->m_textures.end ()) {
	return texture0;
    }

    // a copy: walking the map's own entry would drop textures that are not ready yet (an album cover
    // that only arrives once music plays) for good
    auto chain = it->second;

    do {
	texture0 = chain->texture;

	if (texture0 == nullptr) {
	    if (this->m_previousInput != nullptr && this->m_previousInput->isReady ()) {
		return this->m_previousInput;
	    }

	    if (this->m_input != nullptr && this->m_input->isReady ()) {
		return this->m_input;
	    }
	} else if (texture0->isReady ()) {
	    return texture0;
	}

	chain = chain->next;
    } while (chain != nullptr);

    // got to the end of the chain, use previous input or current input if available
    if (this->m_previousInput != nullptr && this->m_previousInput->isReady ()) {
	return this->m_previousInput;
    }

    // last resort, doesn't matter if the input is ready or not
    return this->m_input;
}

CPass::TextureAnimationState
CPass::resolveTextureAnimationState (const std::shared_ptr<const TextureProvider>& texture) const {
    TextureAnimationState state;

    if (texture == nullptr || !texture->isAnimated ()) {
	return state;
    }

    // scene time, not the driver's wall clock: while recording the scene clock advances one frame per
    // recorded frame, and a wall-clock sprite would play at whatever speed the renderer happens to manage
    double currentRenderTime = fmod (this->m_renderable.getTextureAnimationClock (), this->m_renderable.getAnimationTime ());

    for (const auto& frameCur : texture->getFrames ()) {
	currentRenderTime -= frameCur->frametime;

	if (currentRenderTime > 0.0f) {
	    continue;
	}

	state.currentTexture = frameCur->frameNumber;
	state.translation.x = frameCur->x / texture->getTextureWidth (state.currentTexture);
	state.translation.y = frameCur->y / texture->getTextureHeight (state.currentTexture);

	state.rotation.x = frameCur->width1 / static_cast<float> (texture->getTextureWidth (state.currentTexture));
	state.rotation.y = frameCur->width2 / static_cast<float> (texture->getTextureWidth (state.currentTexture));
	state.rotation.z = frameCur->height2 / static_cast<float> (texture->getTextureHeight (state.currentTexture));
	state.rotation.w = frameCur->height1 / static_cast<float> (texture->getTextureHeight (state.currentTexture));
	break;
    }

    return state;
}

void CPass::bindTextureUnit (int index, const std::shared_ptr<const TextureProvider>& texture, uint32_t frame) const {
    if (texture == nullptr) {
	return;
    }

    glActiveTexture (GL_TEXTURE0 + index);
    glBindTexture (GL_TEXTURE_2D, texture->getTextureID (frame));
}

void CPass::bindTextureOverrides (uint32_t currentTexture, std::shared_ptr<const TextureProvider>& texture0) const {
    for (auto [index, chain] : this->m_textures) {
	// find the expected texture
	auto expectedTexture = chain->texture;

	do {
	    if (expectedTexture == nullptr) {
		if (this->m_previousInput != nullptr && this->m_previousInput->isReady ()) {
		    expectedTexture = this->m_previousInput;
		    break;
		}

		if (this->m_input != nullptr && this->m_input->isReady ()) {
		    expectedTexture = this->m_input;
		    break;
		}
	    } else if (expectedTexture->isReady ()) {
		break;
	    }

	    chain = chain->next;
	    expectedTexture = chain == nullptr ? nullptr : chain->texture;
	} while (chain != nullptr);

	if (expectedTexture == nullptr && this->m_previousInput != nullptr && this->m_previousInput->isReady ()) {
	    expectedTexture = this->m_previousInput;
	}

	if (expectedTexture == nullptr) {
	    expectedTexture = this->m_input;
	}

	this->bindTextureUnit (index, expectedTexture, index == 0 ? currentTexture : 0);

	if (index == 0) {
	    texture0 = expectedTexture;
	}
    }
}

void CPass::setupRenderReferenceUniforms () {
    // add reference uniforms
    for (const auto& value : this->m_referenceUniforms | std::views::values) {
	switch (value->type) {
	    case Double:
		glUniform1d (value->id, *static_cast<const double*> (*value->value));
		break;
	    case Float:
		glUniform1f (value->id, *static_cast<const float*> (*value->value));
		break;
	    case Integer:
		glUniform1i (value->id, *static_cast<const int*> (*value->value));
		break;
	    case Vector4:
		glUniform4fv (value->id, 1, glm::value_ptr (*static_cast<const glm::vec4*> (*value->value)));
		break;
	    case Vector3:
		glUniform3fv (value->id, 1, glm::value_ptr (*static_cast<const glm::vec3*> (*value->value)));
		break;
	    case Vector2:
		glUniform2fv (value->id, 1, glm::value_ptr (*static_cast<const glm::vec2*> (*value->value)));
		break;
	    case Matrix4:
		glUniformMatrix4fv (
		    value->id, 1, GL_FALSE, glm::value_ptr (*static_cast<const glm::mat4*> (*value->value))
		);
		break;
	    case Matrix3:
		glUniformMatrix3fv (
		    value->id, 1, GL_FALSE, glm::value_ptr (*static_cast<const glm::mat3*> (*value->value))
		);
		break;
	    case Matrix4x3: break; // only added by pointer
	}
    }
}

void CPass::setupRenderUniforms () {
    // add uniforms
    for (const auto& value : this->m_uniforms | std::views::values) {
	switch (value->type) {
	    case Double:
		glUniform1dv (value->id, value->count, static_cast<const double*> (value->value));
		break;
	    case Float:
		glUniform1fv (value->id, value->count, static_cast<const float*> (value->value));
		break;
	    case Integer:
		glUniform1iv (value->id, value->count, static_cast<const int*> (value->value));
		break;
	    // vec4/vec3 arrays (the light uniforms) carry their count; everything else is a single value
	    case Vector4:
		glUniform4fv (value->id, value->count, glm::value_ptr (*static_cast<const glm::vec4*> (value->value)));
		break;
	    case Vector3:
		glUniform3fv (value->id, value->count, glm::value_ptr (*static_cast<const glm::vec3*> (value->value)));
		break;
	    case Vector2:
		glUniform2fv (value->id, 1, glm::value_ptr (*static_cast<const glm::vec2*> (value->value)));
		break;
	    case Matrix4:
		glUniformMatrix4fv (
		    value->id, 1, GL_FALSE, glm::value_ptr (*static_cast<const glm::mat4*> (value->value))
		);
		break;
	    case Matrix3:
		glUniformMatrix3fv (
		    value->id, 1, GL_FALSE, glm::value_ptr (*static_cast<const glm::mat3*> (value->value))
		);
		break;
	    case Matrix4x3:
		glUniformMatrix4x3fv (
		    value->id, value->count, GL_FALSE, glm::value_ptr (*static_cast<const glm::mat4x3*> (value->value))
		);
		break;
	}
    }
}

void CPass::setupRenderAttributes () const {
    if (this->m_setupAttribsCallback) {
	this->m_setupAttribsCallback ();
	return;
    }

    for (const auto& cur : this->m_attribs) {
	glEnableVertexAttribArray (cur->id);
	glBindBuffer (GL_ARRAY_BUFFER, *cur->value);
	glVertexAttribPointer (cur->id, cur->elements, cur->type, GL_FALSE, 0, nullptr);

#if !NDEBUG
	glObjectLabel (
	    GL_BUFFER, *cur->value, -1,
	    ("Image " + std::to_string (this->m_renderable.getId ()) + " Pass " + this->m_pass.shader + " " + cur->name)
		.c_str ()
	);
#endif /* DEBUG */
    }
}

void CPass::renderGeometry () const {
    if (this->m_drawGeometryCallback) {
	this->m_drawGeometryCallback ();
	return;
    }

    // start actual rendering now
    glBindBuffer (GL_ARRAY_BUFFER, this->a_Position);
    glDrawArrays (GL_TRIANGLES, 0, 6);
}

void CPass::cleanupRenderSetup () {
    if (this->m_cleanupAttribsCallback) {
	this->m_cleanupAttribsCallback ();
    } else {
	// disable vertex attribs array
	for (const auto& cur : this->m_attribs) {
	    glDisableVertexAttribArray (cur->id);
	}
    }

    // unbind all the used textures
    glActiveTexture (GL_TEXTURE0);
    glBindTexture (GL_TEXTURE_2D, 0);

    // continue on the map from the second texture
    for (const auto& index : this->m_textures | std::views::keys) {
	glActiveTexture (GL_TEXTURE0 + index);
	glBindTexture (GL_TEXTURE_2D, 0);
    }
}

void CPass::render () {
    // set the VAO for now
    glBindVertexArray (this->m_vao);

    const auto& debug = this->getContext ().getApp ().getContext ().settings.render.debug;
    if (debug.passLog) {
	sLog.out (
	    "Render pass object=", this->m_renderable.getId (), " shader=", this->m_pass.shader,
	    " target=", this->m_target.has_value () ? this->m_target.value ().get () : std::string ("<screen/local>"),
	    " drawTo=", this->m_drawTo ? this->m_drawTo->getName () : std::string ("<null>"),
	    " drawSize=", textureSizeLabel (this->m_drawTo), " inputSize=", textureSizeLabel (this->m_input)
	);
	for (const auto* uniformName : { "g_TintColor", "g_CompositeColor", "g_BlendAlpha", "g_CompositeAlpha" }) {
	    const auto uniform = this->m_uniforms.find (uniformName);
	    if (uniform == this->m_uniforms.end ()) {
		continue;
	    }

	    switch (uniform->second->type) {
		case Vector3:
		    {
			const auto* v = static_cast<const glm::vec3*> (uniform->second->value);
			sLog.out ("  uniform ", uniformName, "=", v->x, " ", v->y, " ", v->z);
			break;
		    }
		case Float:
		    {
			const auto* v = static_cast<const float*> (uniform->second->value);
			sLog.out ("  uniform ", uniformName, "=", *v);
			break;
		    }
		default:
		    break;
	    }
	}
    }

    if (this->m_drawTo == nullptr) {
	sLog.error ("Skipping render pass for object ", this->m_renderable.getId (), ": no destination FBO set");
	return;
    }

    if (this->m_input == nullptr) {
	sLog.error ("Skipping render pass for object ", this->m_renderable.getId (), ": no input texture set");
	return;
    }

    this->setupRenderFramebuffer ();
    this->setupRenderTexture ();
    this->setupRenderUniforms ();
    this->setupRenderReferenceUniforms ();
    this->setupRenderAttributes ();
    this->renderGeometry ();
    this->cleanupRenderSetup ();

    for (const auto& [a, b] : this->m_swaps) {
	a->swap (*b);
    }
}

void CPass::swapAfter (std::shared_ptr<CFBO> a, std::shared_ptr<CFBO> b) {
    this->m_swaps.emplace_back (std::move (a), std::move (b));
}

std::shared_ptr<const FBOProvider> CPass::getFBOProvider () const { return this->m_fboProvider; }

const CRenderable& CPass::getRenderable () const { return this->m_renderable; }

void CPass::setDestination (std::shared_ptr<const CFBO> drawTo) { this->m_drawTo = std::move (drawTo); }

void CPass::setInput (std::shared_ptr<const TextureProvider> input) { this->m_input = std::move (input); }

void CPass::setPreviousInput (std::shared_ptr<const TextureProvider> input) {
    this->m_previousInput = std::move (input);
}

void CPass::setModelViewProjectionMatrix (const glm::mat4* projection) {
    this->m_modelViewProjectionMatrix = projection;
    this->m_effectModelViewProjectionMatrix = projection;
}

void CPass::setModelViewProjectionMatrixInverse (const glm::mat4* projection) {
    this->m_modelViewProjectionMatrixInverse = projection;
    this->m_effectModelViewProjectionMatrixInverse = projection;
}

void CPass::setModelMatrix (const glm::mat4* model) {
    this->m_modelMatrix = model;
    this->m_effectModelMatrix = model;
}

void CPass::setEffectMatrices (const glm::mat4* mvp, const glm::mat4* mvpInverse, const glm::mat4* model) {
    this->m_effectModelViewProjectionMatrix = mvp;
    this->m_effectModelViewProjectionMatrixInverse = mvpInverse;
    this->m_effectModelMatrix = model;
}

void CPass::setLayerMatrices (
    const glm::mat4* projection, const glm::mat4* projectionInverse, const glm::mat4* model
) {
    this->m_effectTextureProjectionMatrix = projection;
    this->m_effectTextureProjectionMatrixInverse = projectionInverse;
    this->m_layerModelMatrix = model;
}

void CPass::setViewProjectionMatrix (const glm::mat4* viewProjection) { this->m_viewProjectionMatrix = viewProjection; }

void CPass::setBlendingMode (BlendingMode blendingmode) { this->m_blendingmode = blendingmode; }

BlendingMode CPass::getBlendingMode () const { return this->m_blendingmode; }

void CPass::setDepthSource (const MaterialPass* source) { this->m_depthSource = source; }

void CPass::setTexCoord (GLuint texcoord) { this->a_TexCoord = texcoord; }

void CPass::setPosition (GLuint position) { this->a_Position = position; }

const MaterialPass& CPass::getPass () const { return this->m_pass; }

std::optional<std::reference_wrapper<std::string>> CPass::getTarget () const { return this->m_target; }

Render::Shaders::Shader* CPass::getShader () const { return this->m_shader; }

GLuint CPass::getProgramID () const { return this->m_programID; }

void CPass::setGeometryCallback (
    GeometryCallback setupAttribs, GeometryCallback drawGeometry, GeometryCallback cleanupAttribs
) {
    this->m_setupAttribsCallback = std::move (setupAttribs);
    this->m_drawGeometryCallback = std::move (drawGeometry);
    this->m_cleanupAttribsCallback = std::move (cleanupAttribs);
}

GLuint CPass::compileShader (const char* shader, GLuint type) {
    // reserve shaders in OpenGL
    const GLuint shaderID = glCreateShader (type);

    glShaderSource (shaderID, 1, &shader, nullptr);
    glCompileShader (shaderID);

    GLint result = GL_FALSE;
    int infoLogLength = 0;

    // ensure the vertex shader was correctly compiled
    glGetShaderiv (shaderID, GL_COMPILE_STATUS, &result);
    glGetShaderiv (shaderID, GL_INFO_LOG_LENGTH, &infoLogLength);

    if (infoLogLength > 0) {
	const auto logBuffer = new char[infoLogLength + 1];
	// ensure logBuffer ends with a \0
	memset (logBuffer, 0, infoLogLength + 1);
	// get information about the error
	glGetShaderInfoLog (shaderID, infoLogLength, nullptr, logBuffer);
	// throw an exception about the issue
	std::stringstream buffer;
	buffer << logBuffer << std::endl << "Compiled source code:" << std::endl << shader;
	// free the buffer
	delete[] logBuffer;

	if (result == GL_FALSE) {
	    // shader compilation failed completely, throw an exception
	    sLog.exception (buffer.str ());
	} else {
	    // some warning was emitted, log the error and keep chuging along
	    sLog.error (buffer.str ());
	}
    }

    return shaderID;
}

void CPass::setupShaders () {
    // ensure the constants are defined
    const auto texture0 = this->m_renderable.getTexture ();

    // copy the combos from the pass
    this->m_combos.insert (this->m_pass.combos.begin (), this->m_pass.combos.end ());
    // alpha cut-outs: the shader drops what is under half (3737268876's flowers and ocarina buttons were black cards)
    if (this->m_pass.blending == BlendingMode_AlphaToCoverage) {
	this->m_combos.insert_or_assign ("ALPHATOCOVERAGE", 1);
	this->m_combos.insert_or_assign ("NATIVEBLENDPREP", 2);
    }

    // an "hdr" scene: WE compiles every shader with HDR (genericimage4/generic4 add the emissive
    // overbright and g_Brightness only then; common_blending.h tests it with #ifdef, so never define 0)
    if (this->m_renderable.getScene ().getScene ().hdr) {
	this->m_combos.insert ({ "HDR", 1 });
    }

    // a flat scene: the lit image shaders (genericimage3/4) then look straight at the image instead of from the
    // camera's own point, which slid every light's highlight towards the middle of the screen (3444010160)
    if (!this->m_renderable.getScene ().getScene ().camera.projection.isPerspective) {
	this->m_combos.insert ({ "SCENE_ORTHO", 1 });
    }

    // scene lights: WE defines the counts for every shader (generic*3 declare and loop their arrays on them;
    // the LightingV1 module is generated from them). SHADERVERSION picks generic*3's current light form
    // (colour * radius^2 / d^2) over the < 62 one that ignores the radius. Only with lights, so unlit
    // scenes compile exactly as before
    {
	const auto& lights = this->m_renderable.getScene ().getLightArrays ();
	const std::pair<const char*, size_t> counts[] = {
	    { "LIGHTS_POINT", lights.pointColor.size () },
	    { "LIGHTS_SPOT", lights.spotColor.size () },
	    { "LIGHTS_TUBE", lights.tubeColor.size () },
	    { "LIGHTS_DIRECTIONAL", lights.directionalColor.size () },
	};
	bool any = false;
	for (const auto& [name, count] : counts) {
	    if (count > 0) {
		this->m_combos.insert_or_assign (name, static_cast<int> (count));
		any = true;
	    }
	}
	if (any) {
	    this->m_combos.insert ({ "SHADERVERSION", 62 });
	}
	if (const int shadowed = this->m_renderable.getScene ().getShadowedDirectional (); shadowed >= 0) {
	    this->m_combos.insert_or_assign ("LIGHTS_DIRECTIONAL_SHADOWED", shadowed + 1);
	}
    }

    // TODO: THE VALUES ARE THE SAME AS THE ENUMERATION, SO MAYBE IT HAS TO BE SPECIFIED FOR THE TEXTURE 0 OF ALL
    // ELEMENTS?
    if (texture0 != nullptr) {
	if (texture0->getFormat () == TextureFormat_RG88) {
	    this->m_combos.insert_or_assign ("TEX0FORMAT", 8);
	} else if (texture0->getFormat () == TextureFormat_R8) {
	    this->m_combos.insert_or_assign ("TEX0FORMAT", 9);
	}
    }

    // the other slots too: WE defines TEXnFORMAT for a sampler annotated "formatcombo". An RG88 texture
    // uploads as GL_RG8 and samples alpha as 1, so without TEX1FORMAT DecompressNormal reads x from .w
    // and every pixel gets x = 1: 3351179520's refraction slid its whole background ~0.08 UV sideways
    std::map<int, std::string> named;
    for (const auto* textures : { &this->m_pass.textures, &this->m_pass.usertextures, &this->m_override.textures }) {
	for (const auto& [index, name] : *textures) {
	    named[index] = name;
	}
    }
    const auto addTextureFormats = [this] (const std::map<int, std::string>& textures) {
	for (const auto& [index, name] : textures) {
	    if (index < 1 || name.empty () || name.find ("_rt_") == 0 || name.find ("_alias_") == 0
		|| this->m_fboProvider->find (name) != nullptr) {
		continue;
	    }
	    try {
		const auto texture = this->getContext ().resolveTexture (name);
		if (texture == nullptr) {
		    continue;
		}
		if (const uint32_t components = (texture->getFlags () >> 20) & 0xF; components != 0) {
		    this->m_combos.insert_or_assign (
			"TEX" + std::to_string (index) + "COMPONENTS", static_cast<int> (components)
		    );
		}
		const std::string combo = "TEX" + std::to_string (index) + "FORMAT";
		if (texture->getFormat () == TextureFormat_RG88) {
		    this->m_combos.insert_or_assign (combo, 8);
		} else if (texture->getFormat () == TextureFormat_R8) {
		    this->m_combos.insert_or_assign (combo, 9);
		}
	    } catch (std::exception&) {
		// setupTextureUniforms reports unresolvable textures
	    }
	}
    };
    addTextureFormats (named);

    // TODO: REVIEW THE SHADER TEXTURES HERE, THE ONES PASSED ON TO THE SHADER SHOULD NOT BE IN THE LIST
    // TODO: USED TO BUILD THE TEXTURES LATER
    // use the combos copied from the pass so it includes the texture format
    const std::string& shaderName
	= this->m_override.shaderOverride.has_value () ? this->m_override.shaderOverride.value () : this->m_pass.shader;

    TextureMap passTextures = this->m_pass.textures;
    for (const auto& [index, texture] : this->m_pass.usertextures) {
	passTextures.insert_or_assign (index, texture);
    }

    this->m_shader = new Render::Shaders::Shader (
	this->m_renderable.getAssetLocator (), shaderName, this->m_combos, this->m_override.combos, passTextures,
	this->m_override.textures, this->m_override.constants
    );

    // and the textures the shader itself names for an empty slot, known only now (the shader reads m_combos when it
    // compiles): generic4's toon gradient is an R8 one, so 3453730450's moon was lit in red
    for (const auto* unit : { &this->m_shader->getVertex (), &this->m_shader->getFragment () }) {
	for (const auto& [index, name] : unit->getTextures ()) {
	    if (const auto it = named.find (index); it == named.end () || it->second.empty ()) {
		addTextureFormats ({ { index, name } });
	    }
	}
    }

    const auto [vertex, fragment]
	= Shaders::GLSLContext::get ().toGlsl (this->m_shader->vertex (), this->m_shader->fragment ());

    // compile the shaders
    GLuint vertexShaderID = 0;
    GLuint fragmentShaderID = 0;
    try {
	vertexShaderID = compileShader (vertex.c_str (), GL_VERTEX_SHADER);
	fragmentShaderID = compileShader (fragment.c_str (), GL_FRAGMENT_SHADER);
    } catch (...) {
	// both stages: a driver error in one is often caused by the other's interface
	Shaders::GLSLContext::dumpFailedShader ("gl-vert", vertex);
	Shaders::GLSLContext::dumpFailedShader ("gl-frag", fragment);
	throw;
    }
    // create the final program
    this->m_programID = glCreateProgram ();
    // link the shaders together
    glAttachShader (this->m_programID, vertexShaderID);
    glAttachShader (this->m_programID, fragmentShaderID);
    glLinkProgram (this->m_programID);
    // check that the shader was properly linked
    GLint result = GL_FALSE;
    int infoLogLength = 0;

    glGetProgramiv (this->m_programID, GL_LINK_STATUS, &result);
    glGetProgramiv (this->m_programID, GL_INFO_LOG_LENGTH, &infoLogLength);

    if (infoLogLength > 0) {
	const auto logBuffer = new char[infoLogLength + 1];
	// ensure logBuffer ends with a \0
	memset (logBuffer, 0, infoLogLength + 1);
	// get information about the error
	glGetProgramInfoLog (this->m_programID, infoLogLength, nullptr, logBuffer);
	// throw an exception about the issue
	const std::string message = logBuffer;
	// free the buffer
	delete[] logBuffer;
	if (result == GL_FALSE) {
	    // shader compilation failed completely, throw an exception
	    sLog.exception (message);
	} else {
	    // some warning was emitted, log the error and keep chuging along
	    sLog.error (message);
	}
    }

#if !NDEBUG
    glObjectLabel (GL_PROGRAM, this->m_programID, -1, shaderName.c_str ());
    glObjectLabel (GL_SHADER, vertexShaderID, -1, (shaderName + ".vert").c_str ());
    glObjectLabel (GL_SHADER, fragmentShaderID, -1, (shaderName + ".frag").c_str ());
#endif /* DEBUG */

    // after being liked shaders can be dettached and deleted
    glDetachShader (this->m_programID, vertexShaderID);
    glDetachShader (this->m_programID, fragmentShaderID);

    glDeleteShader (vertexShaderID);
    glDeleteShader (fragmentShaderID);

    // first setup the default values, these will be overwritten by future values
    this->setupShaderVariables ();
    // setup uniforms
    this->setupUniforms ();
    // setup attributes too
    this->setupAttributes ();
    // get information from the program, like uniforms, etc
    // support three textures for now
    this->g_Texture0Rotation = glGetUniformLocation (this->m_programID, "g_Texture0Rotation");
    this->g_Texture0Translation = glGetUniformLocation (this->m_programID, "g_Texture0Translation");
}

void CPass::setupAttributes () {
    this->addAttribute ("a_TexCoord", GL_FLOAT, 2, &this->a_TexCoord);
    this->addAttribute ("a_Position", GL_FLOAT, 3, &this->a_Position);
}

void CPass::setupTextureUniforms () {
    // Only allocate _rt_MipMappedFrameBuffer when a compiled shader actually references that slot:
    // genericimage2/3/4 and generic3/4 declare g_Texture3's default inside #if REFLECTION, which the
    // pre-preprocessor parser still collects even when REFLECTION is off
    const auto resolvePassTexture = [this] (const int index, const std::string& textureName)
	-> std::shared_ptr<const TextureProvider> {
	if (textureName == "_rt_MipMappedFrameBuffer") {
	    const std::string base = "g_Texture" + std::to_string (index);
	    const bool active = glGetUniformLocation (this->m_programID, base.c_str ()) != -1
		|| glGetUniformLocation (this->m_programID, (base + "Resolution").c_str ()) != -1
		|| glGetUniformLocation (this->m_programID, (base + "MipMapInfo").c_str ()) != -1;
	    if (!active) {
		return nullptr;
	    }
	    return this->m_renderable.getScene ().ensureMipMappedFrameBuffer ();
	}
	if (textureName.find ("_rt_") == 0 || textureName.find ("_alias_") == 0) {
	    return this->resolveFBO (textureName);
	}
	// workshop effects declare local FBOs without an _rt_/_alias_ prefix (e.g. bokeh_blur's
	// _downscaled1, bloom's blur_start_2, crt_screen's render_target)
	if (auto fbo = this->m_fboProvider->find (textureName); fbo != nullptr) {
	    return fbo;
	}
	return this->getContext ().resolveTexture (textureName);
    };
    // a slot tied to a user property shows the user's picture when there is one, else the slot keeps its own. WE only
    // looks at slots that have a texture of their own; that one gives the shape the picture is cut to
    const auto resolveUserTexture = [this, &resolvePassTexture] (const int index, const std::string& name)
	-> std::shared_ptr<const TextureProvider> {
	const auto& properties = this->m_renderable.getScene ().getScene ().project.properties;
	if (!properties.contains (name)) {
	    return resolvePassTexture (index, name);
	}
	const std::string* own = nullptr;
	if (const auto it = this->m_override.textures.find (index); it != this->m_override.textures.end ()) {
	    own = &it->second;
	} else if (const auto it = this->m_pass.textures.find (index); it != this->m_pass.textures.end ()) {
	    own = &it->second;
	}
	const auto texture = own != nullptr && !own->empty () ? resolvePassTexture (index, *own) : nullptr;
	if (texture == nullptr) {
	    return nullptr;
	}
	auto user = this->getContext ().resolveUserTexture (
	    this->m_renderable.getScene ().getScene ().project, name, *texture
	);
	// only a layer's own texture gets its video played (CImage); in any other slot it would stay black
	if (user != nullptr && (user->getFlags () & TextureFlags_Video) && user != this->m_renderable.getTexture ()) {
	    sLog.error ("A user video only works as a layer's own picture, not for ", name);
	    return nullptr;
	}
	return user;
    };

    // first set default textures extracted from the shader
    // vertex shader doesn't seem to have texture info
    // but for now just set first vertex's textures
    // and then try with fragment's and override any existing
    for (const auto& [index, textureName] : this->m_shader->getVertex ().getTextures ()) {
	try {
	    auto texture = resolvePassTexture (index, textureName);
	    if (texture == nullptr) {
		continue;
	    }

	    // create chain entry
	    this->m_textures[index] = std::make_shared<TextureChainEntry> (TextureChainEntry {
		.texture = texture,
		.next = nullptr,
	    });
	} catch (std::runtime_error& ex) {
	    sLog.error ("Cannot resolve texture ", textureName, " for fragment shader ", ex.what ());
	}
    }

    for (const auto& [index, textureName] : this->m_shader->getFragment ().getTextures ()) {
	try {
	    auto texture = resolvePassTexture (index, textureName);
	    if (texture == nullptr) {
		continue;
	    }

	    const auto it = this->m_textures.find (index);
	    const auto chain = std::make_shared<TextureChainEntry> (TextureChainEntry {
		.texture = texture,
		.next = it != this->m_textures.end () ? it->second : nullptr,
	    });

	    this->m_textures[index] = chain;
	} catch (std::runtime_error& ex) {
	    sLog.error ("Cannot resolve texture ", textureName, " for fragment shader ", ex.what ());
	}
    }

    for (const auto& [index, textureName] : this->m_pass.textures) {
	try {
	    auto texture = resolvePassTexture (index, textureName);
	    if (texture == nullptr) {
		continue;
	    }

	    const auto it = this->m_textures.find (index);
	    const auto chain = std::make_shared<TextureChainEntry> (TextureChainEntry {
		.texture = texture,
		.next = it != this->m_textures.end () ? it->second : nullptr,
	    });

	    this->m_textures[index] = chain;
	} catch (std::runtime_error& ex) {
	    sLog.error ("Cannot resolve texture ", textureName, " for pass ", ex.what ());
	}
    }

    for (const auto& [index, textureName] : this->m_pass.usertextures) {
	try {
	    auto texture = resolveUserTexture (index, textureName);
	    if (texture == nullptr) {
		continue;
	    }

	    const auto it = this->m_textures.find (index);
	    const auto chain = std::make_shared<TextureChainEntry> (TextureChainEntry {
		.texture = texture,
		.next = it != this->m_textures.end () ? it->second : nullptr,
	    });

	    this->m_textures[index] = chain;
	} catch (std::runtime_error& ex) {
	    sLog.error ("Cannot resolve user texture ", textureName, " for pass ", ex.what ());
	}
    }

    // override any texture
    for (const auto& [index, textureName] : this->m_override.textures) {
	// the editor saves slot 0 as the layer's own ping-pong buffer it saw at save time
	// (_rt_imageLayerComposite_<id>_a/_b); WE reads the previous output there whatever that name says
	// (3152793212: a hidden tint before crt_scan_line left _b empty, the reaper drew black). The shader's
	// own default goes too (3223543799: sine_wave's util/noise drew a band of noise over the scene)
	if (index == 0
	    && textureName.starts_with ("_rt_imageLayerComposite_" + std::to_string (this->m_renderable.getId ()) + "_")) {
	    this->m_textures.erase (index);
	    continue;
	}

	try {
	    auto texture = resolvePassTexture (index, textureName);
	    if (texture == nullptr) {
		continue;
	    }

	    const auto it = this->m_textures.find (index);
	    const auto chain = std::make_shared<TextureChainEntry> (TextureChainEntry {
		.texture = texture,
		.next = it != this->m_textures.end () ? it->second : nullptr,
	    });

	    this->m_textures[index] = chain;
	} catch (std::runtime_error& ex) {
	    sLog.error ("Cannot resolve texture ", textureName, " for override ", ex.what ());
	}
    }

    for (const auto& [index, textureName] : this->m_override.usertextures) {
	try {
	    auto texture = resolveUserTexture (index, textureName);
	    if (texture == nullptr) {
		continue;
	    }

	    const auto it = this->m_textures.find (index);
	    const auto chain = std::make_shared<TextureChainEntry> (TextureChainEntry {
		.texture = texture,
		.next = it != this->m_textures.end () ? it->second : nullptr,
	    });

	    this->m_textures[index] = chain;
	} catch (std::runtime_error& ex) {
	    sLog.error ("Cannot resolve user texture ", textureName, " for override ", ex.what ());
	}
    }

    // binds are set last as they're the most important to be set
    for (const auto& [index, bind] : this->m_binds) {
	std::shared_ptr<const TextureProvider> texture = nullptr;
	if (bind != "previous") {
	    texture = resolvePassTexture (index, bind);
	    if (texture == nullptr) {
		continue;
	    }
	}
	const auto it = this->m_textures.find (index);
	const auto chain = std::make_shared<TextureChainEntry> (TextureChainEntry {
	    .texture = texture,
	    .next = it != this->m_textures.end () ? it->second : nullptr,
	});

	this->m_textures[index] = chain;
    }

    // resolve the main texture
    std::shared_ptr<const TextureProvider> texture = this->resolveTexture (this->m_renderable.getTexture (), 0);
    // no texture of its own ("textures": [null], 3379996991's vapor0 rope particle): slot 0 falls back
    // down its chain to the shader default (util/white) at draw time, so take the resolution from there
    if (const auto it = this->m_textures.find (0); texture == nullptr && it != this->m_textures.end ()) {
	for (auto chain = it->second; chain != nullptr && texture == nullptr; chain = chain->next) {
	    texture = chain->texture;
	}
    }
    if (texture == nullptr) {
	sLog.exception ("No texture 0 for pass of ", this->m_renderable.getId ());
    }
    // register all the texture uniforms with correct values
    this->addUniform ("g_Texture0", 0);
    this->addUniform ("g_Texture1", 1);
    this->addUniform ("g_Texture2", 2);
    this->addUniform ("g_Texture3", 3);
    this->addUniform ("g_Texture4", 4);
    this->addUniform ("g_Texture5", 5);
    this->addUniform ("g_Texture6", 6);
    this->addUniform ("g_Texture7", 7);
    this->addUniform ("g_TextureReductionScale", 1.0f);
    this->m_texture0Resolution = *texture->getResolution ();
    this->addUniform ("g_Texture0Resolution", &this->m_texture0Resolution);
    for (int i = 0; i < 10; i++) {
	this->addUniform ("g_Texture" + std::to_string (i) + "MipMapInfo", 1.0f);
    }
    this->addUniform ("g_Texture0MipMapInfo", texture->getMipMapInfo ());

    for (const auto& [textureIndex, expectedTexture] : this->m_textures) {
	std::ostringstream namestream;

	namestream << "g_Texture" << textureIndex << "Resolution";

	texture = this->resolveTexture (expectedTexture->texture, textureIndex, texture);
	this->addUniform (namestream.str (), texture->getResolution ());
	this->addUniform (
	    "g_Texture" + std::to_string (textureIndex) + "MipMapInfo",
	    texture != nullptr ? texture->getMipMapInfo () : 1.0f
	);
    }

    this->addUniform ("g_Texture0Resolution", &this->m_texture0Resolution);
}

void CPass::setupUniforms () {
    this->setupTextureUniforms ();

    const auto& renderable = this->m_renderable;
    const auto& scene = this->m_renderable.getScene ();
    const auto& sceneData = this->m_renderable.getScene ().getScene ();
    const auto& recorder = this->m_renderable.getScene ().getAudioContext ().getRecorder ();

    // lighting variables
    // by address: a script or a timeline may move them (3696819731 follows the hour)
    this->addUniform ("g_LightAmbientColor", &sceneData.colors.ambient->value->getVec3 ());
    this->addUniform ("g_LightSkylightColor", &sceneData.colors.skylight->value->getVec3 ());
    // scene lights (CScene::updateLights refreshes them every frame; the vectors never resize, so the
    // pointers stay valid)
    {
	const auto& lights = scene.getLightArrays ();
	auto bindArray = [this] (const char* name, const std::vector<glm::vec4>& values) {
	    if (!values.empty ()) {
		this->addUniform (name, values.data (), static_cast<int> (values.size ()));
	    }
	};
	bindArray ("g_LPoint_Color", lights.pointColor);
	bindArray ("g_LPoint_Origin", lights.pointOrigin);
	bindArray ("g_LSpot_Color", lights.spotColor);
	bindArray ("g_LSpot_Origin", lights.spotOrigin);
	bindArray ("g_LSpot_Direction", lights.spotDirection);
	bindArray ("g_LSpot_Exponent", lights.spotExponent);
	bindArray ("g_LTube_Color", lights.tubeColor);
	bindArray ("g_LTube_OriginA", lights.tubeOriginA);
	bindArray ("g_LTube_OriginB", lights.tubeOriginB);
	bindArray ("g_LDirectional_Color", lights.directionalColor);
	bindArray ("g_LDirectional_Direction", lights.directionalDirection);
	if (scene.getShadowedDirectional () >= 0) {
	    this->addUniform ("g_ShadowMap", SHADOW_MAP_UNIT);
	    this->addUniform ("g_ShadowMatrix0", &scene.getShadowMatrix (0));
	    this->addUniform ("g_ShadowMatrix1", &scene.getShadowMatrix (1));
	    this->addUniform ("g_ShadowMatrix2", &scene.getShadowMatrix (2));
	}
	bindArray ("g_LightsColorPremultiplied", lights.legacyColor);
	if (!lights.legacyPosition.empty ()) {
	    this->addUniform (
		"g_LightsPosition", lights.legacyPosition.data (), static_cast<int> (lights.legacyPosition.size ())
	    );
	}
    }
    // register variables like brightness and alpha with some default value
    // by pointer, like g_Color4: alpha and colour are keyframe/script targets. Copied at setup they froze at
    // their load value (3624257712's intro: a black solidlayer, flat shader = g_Alpha, keyed 1 -> 0 over 3.5 s,
    // stayed opaque and hid the whole scene; 3444535389's black eye-cover, script alpha 1 -> 0, hid the cat's eyes)
    // g_Brightness and g_UserAlpha are material constants only: WE's engine has no such uniforms. A layer's brightness
    // goes into its colour (CImage::updateColor4); its alpha doesn't reach genericimage and unversioned genericimage2
    // at all, with or without effects (measured in 2.9.23, test scene 9887000005)
    this->addUniform ("g_Alpha", &renderable.getAlpha ());
    this->addUniform ("g_Color", &renderable.getColor ());
    this->addUniform ("g_Color4", &renderable.getColor4 ());
    if (!this->m_uniforms.contains ("g_CompositeColor")) {
	this->addUniform ("g_CompositeColor", renderable.getCompositeColor ());
    }
    // add some external variables
    this->addUniform ("g_Time", &g_Time);
    this->addUniform ("g_Daytime", &g_Daytime);
    this->addUniform ("g_Frametime", &g_Frametime);
    // add model-view-projection matrix
    this->addUniform ("g_ModelViewProjectionMatrixInverse", &this->m_modelViewProjectionMatrixInverse);
    this->addUniform ("g_ModelViewProjectionMatrix", &this->m_modelViewProjectionMatrix);
    this->addUniform ("g_EffectModelViewProjectionMatrix", &this->m_effectModelViewProjectionMatrix);
    this->addUniform ("g_EffectModelViewProjectionMatrixInverse", &this->m_effectModelViewProjectionMatrixInverse);
    this->addUniform ("g_ModelMatrix", &this->m_modelMatrix);
    this->addUniform ("g_EffectModelMatrix", &this->m_effectModelMatrix);
    this->addUniform ("g_LayerModelMatrix", &this->m_layerModelMatrix);
    this->addUniform ("g_NormalModelMatrix", glm::identity<glm::mat3> ());
    this->addUniform ("g_ViewProjectionMatrix", &this->m_viewProjectionMatrix);
    this->addUniform ("g_PointerPosition", scene.getMousePosition ());
    this->addUniform ("g_PointerPositionLast", scene.getMousePositionLast ());
    this->addUniform ("g_PointerState", scene.getPointerState ());
    this->addUniform ("g_ParallaxPosition", scene.getParallaxPosition ());
    this->addUniform ("g_EffectTextureProjectionMatrix", &this->m_effectTextureProjectionMatrix);
    this->addUniform ("g_EffectTextureProjectionMatrixInverse", &this->m_effectTextureProjectionMatrixInverse);
    const glm::vec2 pixels (scene.getPixelWidth (), scene.getPixelHeight ());
    this->addUniform ("g_Screen", glm::vec3 (pixels, pixels.x / pixels.y));
    this->addUniform ("g_TexelSize", 1.0f / pixels);
    this->addUniform ("g_TexelSizeHalf", 0.5f / pixels);
    this->addUniform ("g_AudioSpectrum16Left", recorder.audio16, 16);
    this->addUniform ("g_AudioSpectrum16Right", recorder.audio16, 16);
    this->addUniform ("g_AudioSpectrum32Left", recorder.audio32, 32);
    this->addUniform ("g_AudioSpectrum32Right", recorder.audio32, 32);
    this->addUniform ("g_AudioSpectrum64Left", recorder.audio64, 64);
    this->addUniform ("g_AudioSpectrum64Right", recorder.audio64, 64);
}

void CPass::addAttribute (const std::string& name, GLint type, GLint elements, const GLuint* value) {
    const GLint id = glGetAttribLocation (this->m_programID, name.c_str ());

    if (id == -1) {
	return;
    }

    this->m_attribs.emplace_back (new AttribEntry (id, name, type, elements, value));
}

template <typename T> void CPass::addUniform (const std::string& name, UniformType type, T value) {
    GLint id = glGetUniformLocation (this->m_programID, name.c_str ());

    // parameter not found, can be ignored
    if (id == -1) {
	return;
    }

    // free the uniform that's already registered if it's there already
    const auto it = this->m_uniforms.find (name);

    if (it != this->m_uniforms.end ()) {
	delete it->second;
    }

    // build a copy of the value and allocate it somewhere
    T* newValue = new T (value);

    // uniform found, add it to the list
    this->m_uniforms.insert_or_assign (name, new UniformEntry (id, name, type, newValue, 1));
}

template <typename T> void CPass::addUniform (const std::string& name, UniformType type, T* value, int count) {
    // this version is used to reference to system variables so things like g_Time works fine
    GLint id = glGetUniformLocation (this->m_programID, name.c_str ());

    // parameter not found, can be ignored
    if (id == -1) {
	return;
    }

    // free the uniform that's already registered if it's there already

    if (const auto it = this->m_uniforms.find (name); it != this->m_uniforms.end ()) {
	delete it->second;
    }

    // uniform found, add it to the list
    this->m_uniforms.insert_or_assign (name, new UniformEntry (id, name, type, value, count));
}

template <typename T> void CPass::addUniform (const std::string& name, UniformType type, T** value) {
    // this version is used to reference to system variables so things like g_Time works fine
    const GLint id = glGetUniformLocation (this->m_programID, name.c_str ());

    // parameter not found, can be ignored
    if (id == -1) {
	return;
    }

    // free the uniform that's already registered if it's there already

    if (const auto it = this->m_uniforms.find (name); it != this->m_uniforms.end ()) {
	delete it->second;
    }

    // uniform found, add it to the list
    this->m_referenceUniforms.insert_or_assign (
	name, new ReferenceUniformEntry (id, name, type, reinterpret_cast<const void**> (value))
    );
}

/**
 * Whether the linked program declares this uniform with the parameter's type. The sources are read before the
 * preprocessor runs, so one name can have two declarations: WE's old clouds has a vec2 g_CloudSpeeds in the vertex
 * shader and a vec4 in the fragment shader, one of them in an inactive #if. GL refuses the upload with the wrong one
 * and the value stays 0 (1415834125's clouds stood still)
 */
static bool isActiveType (GLuint program, const ShaderVariable* value) {
    const char* name = value->getName ().c_str ();
    GLuint index = GL_INVALID_INDEX;
    glGetUniformIndices (program, 1, &name, &index);

    if (index == GL_INVALID_INDEX) {
	return false;
    }

    GLint type = 0;
    glGetActiveUniformsiv (program, 1, &index, GL_UNIFORM_TYPE, &type);

    if (value->is<ShaderVariableFloat> ()) {
	return type == GL_FLOAT || type == GL_BOOL;
    } else if (value->is<ShaderVariableInteger> ()) {
	return type == GL_INT || type == GL_BOOL;
    } else if (value->is<ShaderVariableVector2> ()) {
	return type == GL_FLOAT_VEC2;
    } else if (value->is<ShaderVariableVector3> ()) {
	return type == GL_FLOAT_VEC3;
    } else if (value->is<ShaderVariableVector4> ()) {
	return type == GL_FLOAT_VEC4;
    }

    return false;
}

void CPass::setupShaderVariables () {
    // WE 2.9.23 (FUN_14033e7d0) maps a material name to one uniform per shader stage, the last active one that has it
    const auto applyConstant = [this] (const std::string& name, const DynamicValue* setting) {
	for (const auto* unit : { &this->m_shader->getVertex (), &this->m_shader->getFragment () }) {
	    const ShaderVariable* last = nullptr;

	    for (const auto& cur : unit->getParameters ()) {
		if (cur->getIdentifierName () == name && isActiveType (this->m_programID, cur)) {
		    last = cur;
		}
	    }

	    if (last != nullptr) {
		this->addUniform (last, setting);
	    }
	}
    };

    for (const auto& cur : this->m_shader->getVertex ().getParameters ()) {
	if (!this->m_uniforms.contains (cur->getName ()) && isActiveType (this->m_programID, cur)) {
	    this->addUniform (cur);
	}
    }

    for (const auto& cur : this->m_shader->getFragment ().getParameters ()) {
	if (!this->m_uniforms.contains (cur->getName ()) && isActiveType (this->m_programID, cur)) {
	    this->addUniform (cur);
	}
    }

    // apply material pass constants (e.g. constantshadervalues from the material JSON)
    for (const auto& [name, value] : this->m_pass.constants) {
	applyConstant (name, value->value.get ());
    }

    // apply override constants (highest priority, overrides both defaults and pass constants)
    for (const auto& [name, value] : this->m_override.constants) {
	applyConstant (name, value->value.get ());
    }
}

// define some basic methods for the template
void CPass::addUniform (ShaderVariable* value) {
    // no need to re-implement this, call the version that takes a CDynamicValue as second parameter
    // and that handles casting and everything
    this->addUniform (value, value);
}

void CPass::addUniform (const ShaderVariable* value, const DynamicValue* setting) {
    if (value->is<ShaderVariableFloat> ()) {
	this->addUniform (value->getName (), &setting->getFloat ());
    } else if (value->is<ShaderVariableInteger> ()) {
	this->addUniform (value->getName (), &setting->getInt ());
    } else if (value->is<ShaderVariableVector2> ()) {
	this->addUniform (value->getName (), &setting->getVec2 ());
    } else if (value->is<ShaderVariableVector3> ()) {
	this->addUniform (value->getName (), &setting->getVec3 ());
    } else if (value->is<ShaderVariableVector4> ()) {
	this->addUniform (value->getName (), &setting->getVec4 ());
    } else {
	sLog.error ("Cannot convert setting dynamic value  to ", value->getName (), ". Using default value");
    }
}

void CPass::addUniform (const std::string& name, int value) { this->addUniform (name, UniformType::Integer, value); }

void CPass::addUniform (const std::string& name, const int* value, int count) {
    this->addUniform (name, UniformType::Integer, value, count);
}

void CPass::addUniform (const std::string& name, const int** value) {
    this->addUniform (name, UniformType::Integer, value);
}

void CPass::addUniform (const std::string& name, double value) { this->addUniform (name, UniformType::Double, value); }

void CPass::addUniform (const std::string& name, const double* value, int count) {
    this->addUniform (name, UniformType::Double, value, count);
}

void CPass::addUniform (const std::string& name, const double** value) {
    this->addUniform (name, UniformType::Double, value);
}

void CPass::addUniform (const std::string& name, float value) { this->addUniform (name, UniformType::Float, value); }

void CPass::addUniform (const std::string& name, const float* value, int count) {
    this->addUniform (name, UniformType::Float, value, count);
}

void CPass::addUniform (const std::string& name, const float** value) {
    this->addUniform (name, UniformType::Float, value);
}

void CPass::addUniform (const std::string& name, glm::vec2 value) {
    this->addUniform (name, UniformType::Vector2, value);
}

void CPass::addUniform (const std::string& name, const glm::vec2* value) {
    this->addUniform (name, UniformType::Vector2, value, 1);
}

void CPass::addUniform (const std::string& name, const glm::vec2** value) {
    this->addUniform (name, UniformType::Vector2, value, 1);
}

void CPass::addUniform (const std::string& name, glm::vec3 value) {
    this->addUniform (name, UniformType::Vector3, value);
}

void CPass::addUniform (const std::string& name, const glm::vec3* value, int count) {
    this->addUniform (name, UniformType::Vector3, value, count);
}

void CPass::addUniform (const std::string& name, const glm::vec3** value) {
    this->addUniform (name, UniformType::Vector3, value);
}

void CPass::addUniform (const std::string& name, const glm::vec4 value) {
    this->addUniform (name, UniformType::Vector4, value);
}

void CPass::addUniform (const std::string& name, const glm::vec4* value, int count) {
    this->addUniform (name, UniformType::Vector4, value, count);
}

void CPass::addUniform (const std::string& name, const glm::vec4** value) {
    this->addUniform (name, UniformType::Vector4, value);
}

void CPass::addUniform (const std::string& name, const glm::mat3& value) {
    this->addUniform (name, UniformType::Matrix3, value);
}

void CPass::addUniform (const std::string& name, const glm::mat3* value) {
    this->addUniform (name, UniformType::Matrix3, value, 1);
}

void CPass::addUniform (const std::string& name, const glm::mat4x3* value, int count) {
    this->addUniform (name, UniformType::Matrix4x3, value, count);
}

void CPass::addUniform (const std::string& name, const glm::mat3** value) {
    this->addUniform (name, UniformType::Matrix3, value);
}

void CPass::addUniform (const std::string& name, const glm::mat4 value) {
    this->addUniform (name, UniformType::Matrix4, value);
}

void CPass::addUniform (const std::string& name, const glm::mat4* value) {
    this->addUniform (name, UniformType::Matrix4, value, 1);
}

void CPass::addUniform (const std::string& name, const glm::mat4** value) {
    this->addUniform (name, UniformType::Matrix4, value);
}
