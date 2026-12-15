#include "CWallpaper.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"
#include "WallpaperEngine/Render/Wallpapers/CVideo.h"
#include "WallpaperEngine/Render/Wallpapers/CWeb.h"

#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Data/Model/Wallpaper.h"

#include <chrono>

#include <stb_image.h>

using namespace WallpaperEngine::Render;

CWallpaper::CWallpaper (
    const Wallpaper& wallpaperData, RenderContext& context, AudioContext& audioContext,
    const WallpaperState::TextureUVsScaling& scalingMode, const uint32_t& clampMode
) :
    ContextAware (context), FBOProvider (nullptr), m_wallpaperData (wallpaperData), m_audioContext (audioContext),
    m_state (scalingMode, clampMode) {
    // generate the VAO to stop opengl from complaining
    glGenVertexArrays (1, &this->m_vaoBuffer);
    glBindVertexArray (this->m_vaoBuffer);

    this->setupShaders ();

    constexpr GLfloat texCoords[] = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 1.0f };

    // inverted positions so the final texture is rendered properly
    constexpr GLfloat position[] = { -1.0f, 1.0f,  0.0f, 1.0,  1.0f, 0.0f, -1.0f, -1.0f, 0.0f,
				     -1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f,  -1.0f, 0.0f };

    glGenBuffers (1, &this->m_texCoordBuffer);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_texCoordBuffer);
    glBufferData (GL_ARRAY_BUFFER, sizeof (texCoords), texCoords, GL_STATIC_DRAW);

    glGenBuffers (1, &this->m_positionBuffer);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_positionBuffer);
    glBufferData (GL_ARRAY_BUFFER, sizeof (position), position, GL_STATIC_DRAW);
}

CWallpaper::~CWallpaper () {
    // destroy shader programs
    GLuint attachedShaders[2];
    GLsizei attachedCount = 0;

    // destroy shaders (we only attach 2 to each program)
    glGetAttachedShaders (this->m_shader, 2, &attachedCount, attachedShaders);

    for (auto i = 0; i < attachedCount; i++) {
	glDeleteShader (attachedShaders[i]);
    }

    glDeleteProgram (this->m_shader);

    // destroy used buffers
    glDeleteBuffers (1, &this->m_texCoordBuffer);
    glDeleteBuffers (1, &this->m_positionBuffer);
    glDeleteVertexArrays (1, &this->m_vaoBuffer);
}

const AssetLocator& CWallpaper::getAssetLocator () const { return *this->m_wallpaperData.project.assetLocator; }

const Wallpaper& CWallpaper::getWallpaperData () const { return this->m_wallpaperData; }

GLuint CWallpaper::getWallpaperFramebuffer () const { return this->m_sceneFBO->getFramebuffer (); }

GLuint CWallpaper::getWallpaperTexture () const { return this->m_sceneFBO->getTextureID (0); }

void CWallpaper::setupShaders () {
    // reserve shaders in OpenGL
    const GLuint vertexShaderID = glCreateShader (GL_VERTEX_SHADER);

    // give shader's source code to OpenGL to be compiled
    const char* sourcePointer = "#version 330\n"
				"precision highp float;\n"
				"in vec3 a_Position;\n"
				"in vec2 a_TexCoord;\n"
				"out vec2 v_TexCoord;\n"
				"void main () {\n"
				"gl_Position = vec4 (a_Position, 1.0);\n"
				"v_TexCoord = a_TexCoord;\n"
				"}";

    glShaderSource (vertexShaderID, 1, &sourcePointer, nullptr);
    glCompileShader (vertexShaderID);

    GLint result = GL_FALSE;
    int infoLogLength = 0;

    // ensure the vertex shader was correctly compiled
    glGetShaderiv (vertexShaderID, GL_COMPILE_STATUS, &result);
    glGetShaderiv (vertexShaderID, GL_INFO_LOG_LENGTH, &infoLogLength);

    if (infoLogLength > 0) {
	const auto logBuffer = new char[infoLogLength + 1];
	// ensure logBuffer ends with a \0
	memset (logBuffer, 0, infoLogLength + 1);
	// get information about the error
	glGetShaderInfoLog (vertexShaderID, infoLogLength, nullptr, logBuffer);
	// throw an exception about the issue
	const std::string message = logBuffer;
	// free the buffer
	delete[] logBuffer;
	// throw an exception
	sLog.exception (message);
    }

    // reserve shaders in OpenGL
    const GLuint fragmentShaderID = glCreateShader (GL_FRAGMENT_SHADER);

    // give shader's source code to OpenGL to be compiled
    sourcePointer = "#version 330\n"
		    "precision highp float;\n"
		    "uniform sampler2D g_Texture0;\n"
		    "in vec2 v_TexCoord;\n"
		    "out vec4 out_FragColor;\n"
		    "void main () {\n"
		    "out_FragColor = texture (g_Texture0, v_TexCoord);\n"
		    "}";

    // A transparent overlay is graded, dimmed and faded here, since the compositor puts it over a video that
    // Quickshell grades and dims itself. The lookup is Quickshell's shaders/grade.frag (a 64^3 LUT as 64 blue
    // slices side by side, red/green bilinear, blue mixed here), on un-premultiplied colour. A pixel with no
    // coverage but some colour is additive light: graded as it is
    static const char* TRANSPARENT_FRAGMENT
	= "#version 330\n"
	  "precision highp float;\n"
	  "uniform sampler2D g_Texture0;\n"
	  "uniform sampler2D g_Lut;\n"
	  "uniform int u_Grade;\n"
	  "uniform vec4 u_Dim;\n"
	  "uniform float u_Opacity;\n"
	  "in vec2 v_TexCoord;\n"
	  "out vec4 out_FragColor;\n"
	  "vec3 lookup (vec3 c) {\n"
	  "    c = clamp (c, 0.0, 1.0);\n"
	  "    float b = c.b * 63.0;\n"
	  "    float b0 = floor (b);\n"
	  "    float b1 = min (b0 + 1.0, 63.0);\n"
	  "    float x = c.r * 63.0 + 0.5;\n"
	  "    float y = (c.g * 63.0 + 0.5) / 64.0;\n"
	  "    vec3 s0 = texture (g_Lut, vec2 ((b0 * 64.0 + x) / 4096.0, y)).rgb;\n"
	  "    vec3 s1 = texture (g_Lut, vec2 ((b1 * 64.0 + x) / 4096.0, y)).rgb;\n"
	  "    return mix (s0, s1, b - b0);\n"
	  "}\n"
	  "void main () {\n"
	  "    vec4 t = texture (g_Texture0, v_TexCoord);\n"
	  "    float a = t.a;\n"
	  "    bool covered = a > 0.5 / 255.0;\n"
	  "    vec3 c = covered ? t.rgb / a : t.rgb;\n"
	  "    if (u_Grade == 1) c = lookup (c);\n"
	  "    c = covered ? mix (c, u_Dim.rgb, u_Dim.a) : c * (1.0 - u_Dim.a);\n"
	  "    out_FragColor = vec4 (covered ? c * a : c, a) * u_Opacity;\n"
	  "}";

    if (this->getContext ().getApp ().getContext ().settings.render.transparent) {
	sourcePointer = TRANSPARENT_FRAGMENT;
    }

    glShaderSource (fragmentShaderID, 1, &sourcePointer, nullptr);
    glCompileShader (fragmentShaderID);

    result = GL_FALSE;
    infoLogLength = 0;

    // ensure the vertex shader was correctly compiled
    glGetShaderiv (fragmentShaderID, GL_COMPILE_STATUS, &result);
    glGetShaderiv (fragmentShaderID, GL_INFO_LOG_LENGTH, &infoLogLength);

    if (infoLogLength > 0) {
	const auto logBuffer = new char[infoLogLength + 1];
	// ensure logBuffer ends with a \0
	memset (logBuffer, 0, infoLogLength + 1);
	// get information about the error
	glGetShaderInfoLog (fragmentShaderID, infoLogLength, nullptr, logBuffer);
	// throw an exception about the issue
	const std::string message = logBuffer;
	// free the buffer
	delete[] logBuffer;
	// throw an exception
	sLog.exception (message);
    }

    // create the final program
    this->m_shader = glCreateProgram ();
    // link the shaders together
    glAttachShader (this->m_shader, vertexShaderID);
    glAttachShader (this->m_shader, fragmentShaderID);
    glLinkProgram (this->m_shader);
    // check that the shader was properly linked
    result = GL_FALSE;
    infoLogLength = 0;

    glGetProgramiv (this->m_shader, GL_LINK_STATUS, &result);
    glGetProgramiv (this->m_shader, GL_INFO_LOG_LENGTH, &infoLogLength);

    if (infoLogLength > 0) {
	const auto logBuffer = new char[infoLogLength + 1];
	// ensure logBuffer ends with a \0
	memset (logBuffer, 0, infoLogLength + 1);
	// get information about the error
	glGetProgramInfoLog (this->m_shader, infoLogLength, nullptr, logBuffer);
	// throw an exception about the issue
	const std::string message = logBuffer;
	// free the buffer
	delete[] logBuffer;
	// throw an exception
	sLog.exception (message);
    }

    // after being liked shaders can be dettached and deleted
    glDetachShader (this->m_shader, vertexShaderID);
    glDetachShader (this->m_shader, fragmentShaderID);

    glDeleteShader (vertexShaderID);
    glDeleteShader (fragmentShaderID);

    // get textures
    this->g_Texture0 = glGetUniformLocation (this->m_shader, "g_Texture0");
    this->a_Position = glGetAttribLocation (this->m_shader, "a_Position");
    this->a_TexCoord = glGetAttribLocation (this->m_shader, "a_TexCoord");
    this->g_Lut = glGetUniformLocation (this->m_shader, "g_Lut");
    this->u_Grade = glGetUniformLocation (this->m_shader, "u_Grade");
    this->u_Dim = glGetUniformLocation (this->m_shader, "u_Dim");
    this->u_Opacity = glGetUniformLocation (this->m_shader, "u_Opacity");
}

bool CWallpaper::updateLut () {
    const auto& overlay = this->getContext ().getApp ().getContext ().state.overlay;

    if (overlay.gradeSerial != this->m_lutSerial) {
	this->m_lutSerial = overlay.gradeSerial;

	if (this->m_lutTexture != GL_NONE) {
	    glDeleteTextures (1, &this->m_lutTexture);
	    this->m_lutTexture = GL_NONE;
	}

	if (!overlay.grade.empty ()) {
	    int width = 0, height = 0, channels = 0;
	    stbi_uc* pixels = stbi_load (overlay.grade.c_str (), &width, &height, &channels, 4);

	    if (pixels == nullptr || width != 4096 || height != 64) {
		sLog.error ("Grade LUT must be a 4096x64 image: ", overlay.grade);
	    } else {
		glGenTextures (1, &this->m_lutTexture);
		glBindTexture (GL_TEXTURE_2D, this->m_lutTexture);
		// bilinear and clamped, as the lookup relies on for red and green
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	    }

	    stbi_image_free (pixels);
	}
    }

    return this->m_lutTexture != GL_NONE;
}

void CWallpaper::setDestinationFramebuffer (GLuint framebuffer) { this->m_destFramebuffer = framebuffer; }

void CWallpaper::setSpanInfo (const SpanInfo& spanInfo) { this->m_spanInfo = spanInfo; }

const CWallpaper::SpanInfo* CWallpaper::getSpanInfo () const {
    return this->m_spanInfo.has_value () ? &this->m_spanInfo.value () : nullptr;
}

void CWallpaper::updateUVs (const glm::ivec4& viewport, const bool vflip) {
    // update UVs if something has changed, otherwise use old values
    if (this->m_state.hasChanged (viewport, vflip, this->getWidth (), this->getHeight ())) {
	// Update wallpaper state
	this->m_state.updateState (viewport, vflip, this->getWidth (), this->getHeight ());
    }
}

void CWallpaper::render (
    const glm::ivec4& viewport, const bool vflip, const glm::ivec2& globalPosition, const glm::ivec2& logicalSize
) {
    // Get current frame counter from the driver to avoid redundant scene renders
    const uint32_t currentFrame = this->getContext ().getDriver ().getFrameCounter ();
    const bool needsSceneRender = (currentFrame != this->m_lastRenderedFrame);
    const glm::ivec4 sceneViewport = this->m_spanInfo.has_value ()
	? glm::ivec4 { 0, 0, this->m_spanInfo->totalBounds.z, this->m_spanInfo->totalBounds.w }
	: viewport;

#if !NDEBUG
    glPushDebugGroup (GL_DEBUG_SOURCE_APPLICATION, 0, -1, "Rendering scene");
#endif /* !NDEBUG */
    if (needsSceneRender) {
	this->renderFrame (sceneViewport);
	this->m_lastRenderedFrame = currentFrame;
    }
#if !NDEBUG
    glPopDebugGroup ();
    glPushDebugGroup (GL_DEBUG_SOURCE_APPLICATION, 0, -1, "Rendering scene to output");
#endif /* !NDEBUG */

    float ustart, uend, vstart, vend;

    if (this->m_spanInfo.has_value ()) {
	// Span mode: treat bounding box as virtual viewport, scale wallpaper using
	// the normal scaling rules (fill/fit/stretch/default), then slice per monitor.
	const auto& span = this->m_spanInfo.value ();
	const float spanW = static_cast<float> (span.totalBounds.z);
	const float spanH = static_cast<float> (span.totalBounds.w);
	const float spanX = static_cast<float> (span.totalBounds.x);
	const float spanY = static_cast<float> (span.totalBounds.y);

	// Compute base UVs for the wallpaper scaled to the bounding box
	this->updateUVs (span.totalBounds, vflip);
	auto [baseUstart, baseUend, baseVstart, baseVend] = this->m_state.getTextureUVs ();

	// This viewport's relative position within the bounding box [0..1]
	// Use logicalSize (same coordinate space as globalPosition and totalBounds)
	const float relLeft = (static_cast<float> (globalPosition.x) - spanX) / spanW;
	const float relRight = (static_cast<float> (globalPosition.x + logicalSize.x) - spanX) / spanW;
	const float relTop = (static_cast<float> (globalPosition.y) - spanY) / spanH;
	const float relBottom = (static_cast<float> (globalPosition.y + logicalSize.y) - spanY) / spanH;

	// Interpolate within the base UVs to get this viewport's slice
	const float baseURange = baseUend - baseUstart;
	const float baseVRange = baseVend - baseVstart;

	ustart = baseUstart + relLeft * baseURange;
	uend = baseUstart + relRight * baseURange;
	vstart = baseVstart + relTop * baseVRange;
	vend = baseVstart + relBottom * baseVRange;

	// Log span debug info only on first few frames
	if (this->m_lastRenderedFrame < 5) {
	    sLog.debug (
		"SPAN DEBUG: viewport=", viewport.z, "x", viewport.w, " globalPos=(", globalPosition.x, ",",
		globalPosition.y, ")", " span=(", span.totalBounds.x, ",", span.totalBounds.y, ",", span.totalBounds.z,
		",", span.totalBounds.w, ")", " rel=[", relLeft, ",", relRight, "]x[", relTop, ",", relBottom, "]",
		" baseUV=[", baseUstart, ",", baseUend, "]x[", baseVstart, ",", baseVend, "]", " finalUV=[", ustart,
		",", uend, "]x[", vstart, ",", vend, "]"
	    );
	}
    } else {
	// Normal mode: compute UVs based on viewport dimensions and wallpaper resolution
	updateUVs (viewport, vflip);
	auto uvs = this->m_state.getTextureUVs ();
	ustart = uvs.ustart;
	uend = uvs.uend;
	vstart = uvs.vstart;
	vend = uvs.vend;
    }

    const GLfloat texCoords[] = {
	ustart, vstart, uend, vstart, ustart, vend, ustart, vend, uend, vstart, uend, vend,
    };

    glViewport (viewport.x, viewport.y, viewport.z, viewport.w);

    glBindFramebuffer (GL_FRAMEBUFFER, this->m_destFramebuffer);

    glBindVertexArray (this->m_vaoBuffer);

    glDisable (GL_BLEND);
    glDisable (GL_DEPTH_TEST);
    glDisable (GL_CULL_FACE);
    // do not use any shader
    glUseProgram (this->m_shader);
    // activate scene texture
    glActiveTexture (GL_TEXTURE0);
    glBindTexture (GL_TEXTURE_2D, this->getWallpaperTexture ());
    // set uniforms and attribs
    glEnableVertexAttribArray (this->a_TexCoord);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_texCoordBuffer);
    glBufferData (GL_ARRAY_BUFFER, sizeof (texCoords), texCoords, GL_STATIC_DRAW);
    glVertexAttribPointer (this->a_TexCoord, 2, GL_FLOAT, GL_FALSE, 0, nullptr);

    glEnableVertexAttribArray (this->a_Position);
    glBindBuffer (GL_ARRAY_BUFFER, this->m_positionBuffer);
    glVertexAttribPointer (this->a_Position, 3, GL_FLOAT, GL_FALSE, 0, nullptr);

    glUniform1i (this->g_Texture0, 0);

    if (this->getContext ().getApp ().getContext ().settings.render.transparent) {
	const auto& overlay = this->getContext ().getApp ().getContext ().state.overlay;
	const double now
	    = std::chrono::duration<double> (std::chrono::steady_clock::now ().time_since_epoch ()).count ();
	float opacity = overlay.opacityTo;

	if (overlay.rampDuration > 0.0 && now < overlay.rampStart + overlay.rampDuration) {
	    const float t = static_cast<float> (std::max (0.0, now - overlay.rampStart) / overlay.rampDuration);
	    opacity = overlay.opacityFrom + (overlay.opacityTo - overlay.opacityFrom) * t;
	}

	const bool grade = this->updateLut ();

	glActiveTexture (GL_TEXTURE1);
	glBindTexture (GL_TEXTURE_2D, grade ? this->m_lutTexture : this->getWallpaperTexture ());
	glActiveTexture (GL_TEXTURE0);
	glUniform1i (this->g_Lut, 1);
	glUniform1i (this->u_Grade, grade ? 1 : 0);
	glUniform4f (this->u_Dim, overlay.dim.r, overlay.dim.g, overlay.dim.b, overlay.dim.a);
	glUniform1f (this->u_Opacity, opacity);
    }

    // write the framebuffer as is to the screen
    glBindBuffer (GL_ARRAY_BUFFER, this->m_texCoordBuffer);
    glDrawArrays (GL_TRIANGLES, 0, 6);

#if !NDEBUG
    glPopDebugGroup ();
#endif /* !NDEBUG */
}

void CWallpaper::setPause (bool newState) { }

void CWallpaper::setupFramebuffers () {
    const uint32_t width = this->getPixelWidth ();
    const uint32_t height = this->getPixelHeight ();
    const uint32_t clamp = this->m_state.getClampingMode ();

    // create framebuffer for the scene
    this->m_sceneFBO = this->create (
	"_rt_FullFrameBuffer", this->m_floatFramebuffers ? TextureFormat_RGBA16161616f : TextureFormat_ARGB8888, clamp,
	1.0, { width, height }, { width, height }
    );

}

AudioContext& CWallpaper::getAudioContext () const { return this->m_audioContext; }

const WallpaperState& CWallpaper::getState () const { return this->m_state; }

std::shared_ptr<const CFBO> CWallpaper::findFBO (const std::string& name) const {
    auto fbo = this->find (name);

    if (fbo == nullptr && name == "_rt_MipMappedFrameBuffer") {
	return const_cast<CWallpaper*> (this)->ensureMipMappedFrameBuffer ();
    }

    if (fbo == nullptr) {
	sLog.exception ("Cannot find FBO ", name);
    }

    return fbo;
}

std::shared_ptr<const CFBO> CWallpaper::getFBO () const { return this->m_sceneFBO; }

std::shared_ptr<const CFBO> CWallpaper::ensureMipMappedFrameBuffer () {
    if (this->m_mipMappedFBO != nullptr) {
	return this->m_mipMappedFBO;
    }

    const uint32_t width = this->m_sceneFBO->getRealWidth ();
    const uint32_t height = this->m_sceneFBO->getRealHeight ();
    const uint32_t clamp = this->m_state.getClampingMode ();
    const uint32_t mipLevels = CFBO::mipCountFor (width, height);

    GLint prevFbo = 0;
    GLint prevTex = 0;
    glGetIntegerv (GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv (GL_TEXTURE_BINDING_2D, &prevTex);

    this->m_mipMappedFBO = this->create (
	"_rt_MipMappedFrameBuffer",
	this->m_floatFramebuffers ? TextureFormat_RGBA16161616f : TextureFormat_ARGB8888, clamp, 1.0f,
	{ width, height }, { width, height }, mipLevels
    );

    glBindFramebuffer (GL_FRAMEBUFFER, prevFbo);
    glBindTexture (GL_TEXTURE_2D, prevTex);
    return this->m_mipMappedFBO;
}

void CWallpaper::updateMipMappedFrameBuffer () const {
    if (this->m_mipMappedFBO == nullptr) {
	return;
    }

    GLint prevRead = 0;
    GLint prevDraw = 0;
    glGetIntegerv (GL_READ_FRAMEBUFFER_BINDING, &prevRead);
    glGetIntegerv (GL_DRAW_FRAMEBUFFER_BINDING, &prevDraw);
    GLboolean mask[4];
    glGetBooleanv (GL_COLOR_WRITEMASK, mask);
    const GLboolean scissor = glIsEnabled (GL_SCISSOR_TEST);
    glDisable (GL_SCISSOR_TEST);
    glColorMask (GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer (GL_READ_FRAMEBUFFER, this->m_sceneFBO->getFramebuffer ());
    glBindFramebuffer (GL_DRAW_FRAMEBUFFER, this->m_mipMappedFBO->getFramebuffer ());
    const GLint w = static_cast<GLint> (this->m_sceneFBO->getRealWidth ());
    const GLint h = static_cast<GLint> (this->m_sceneFBO->getRealHeight ());
    glBlitFramebuffer (0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer (GL_READ_FRAMEBUFFER, prevRead);
    glBindFramebuffer (GL_DRAW_FRAMEBUFFER, prevDraw);
    glColorMask (mask[0], mask[1], mask[2], mask[3]);
    if (scissor) {
	glEnable (GL_SCISSOR_TEST);
    }
    this->m_mipMappedFBO->generateMipmaps ();
}


std::unique_ptr<CWallpaper> CWallpaper::fromWallpaper (
    const Wallpaper& wallpaper, RenderContext& context, AudioContext& audioContext,
    WebBrowser::WebBrowserContext* browserContext, const WallpaperState::TextureUVsScaling& scalingMode,
    const uint32_t& clampMode
) {
    if (wallpaper.is<Scene> ()) {
	return std::make_unique<WallpaperEngine::Render::Wallpapers::CScene> (
	    wallpaper, context, audioContext, scalingMode, clampMode
	);
    }

    if (wallpaper.is<Video> ()) {
	return std::make_unique<WallpaperEngine::Render::Wallpapers::CVideo> (
	    wallpaper, context, audioContext, scalingMode, clampMode
	);
    }

    if (wallpaper.is<Web> ()) {
	return std::make_unique<WallpaperEngine::Render::Wallpapers::CWeb> (
	    wallpaper, context, audioContext, *browserContext, scalingMode, clampMode
	);
    }

    sLog.exception ("Unsupported wallpaper type");
}
