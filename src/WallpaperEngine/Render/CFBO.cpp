#include "CFBO.h"
#include "WallpaperEngine/Logging/Log.h"

#include <algorithm>
#include <cmath>

using namespace WallpaperEngine::Render;

namespace {
// a layer can be longer than the GPU's largest texture (2902406982 has one of 30000x4): its buffer is squeezed
// on that axis, the quad it's drawn on keeps its size. A side of 0 gets one pixel: 3396722575's hidden audio layer
// is 64x0, and an empty framebuffer stopped the whole scene
uint32_t clampToTextureLimit (const uint32_t size) {
    GLint limit = 0;
    glGetIntegerv (GL_MAX_TEXTURE_SIZE, &limit);
    return std::max (limit > 0 ? std::min (size, static_cast<uint32_t> (limit)) : size, 1u);
}

// an empty image for the bound texture. Half float for an "hdr" scene's framebuffers (values over 1.0 survive to
// the bloom) and for effect buffers that ask for it (the fluid simulation's signed velocity)
void allocate (const TextureFormat format, const uint32_t width, const uint32_t height) {
    GLint internal = GL_RGBA8;
    GLenum layout = GL_RGBA, type = GL_UNSIGNED_BYTE;
    switch (format) {
	case TextureFormat_RGBA16161616f: internal = GL_RGBA16F; type = GL_HALF_FLOAT; break;
	case TextureFormat_RG1616f: internal = GL_RG16F; layout = GL_RG; type = GL_HALF_FLOAT; break;
	case TextureFormat_R16f: internal = GL_R16F; layout = GL_RED; type = GL_HALF_FLOAT; break;
	case TextureFormat_RG88: internal = GL_RG8; layout = GL_RG; break;
	case TextureFormat_R8: internal = GL_R8; layout = GL_RED; break;
	default: break;
    }
    glTexImage2D (GL_TEXTURE_2D, 0, internal, width, height, 0, layout, type, nullptr);
}
} // namespace

uint32_t CFBO::mipCountFor (const uint32_t width, const uint32_t height) {
    const auto halfNextPow2 = [] (uint32_t v) -> uint32_t {
	if (v <= 1) {
	    return 1;
	}
	v -= 1;
	v |= v >> 1;
	v |= v >> 2;
	v |= v >> 4;
	v |= v >> 8;
	v |= v >> 16;
	return (v + 1) >> 1;
    };
    const int dW = static_cast<int> (std::log2 (static_cast<double> (halfNextPow2 (width))));
    const int dH = static_cast<int> (std::log2 (static_cast<double> (halfNextPow2 (height))));
    return static_cast<uint32_t> (std::max (1, std::min (dW, dH) - 2));
}

CFBO::CFBO (
    std::string name, const TextureFormat format, const uint32_t flags, const float scale, uint32_t realWidth,
    uint32_t realHeight, uint32_t textureWidth, uint32_t textureHeight, const uint32_t mipLevels
) : m_scale (scale), m_name (std::move (name)), m_format (format), m_flags (flags),
    m_mipLevels (std::max (1u, mipLevels)) {
    realWidth = clampToTextureLimit (realWidth);
    realHeight = clampToTextureLimit (realHeight);
    textureWidth = clampToTextureLimit (textureWidth);
    textureHeight = clampToTextureLimit (textureHeight);
    // create an empty texture that'll be free'd so the FBO is transparent
    constexpr GLenum drawBuffers[1] = { GL_COLOR_ATTACHMENT0 };
    // create the main framebuffer
    glGenFramebuffers (1, &this->m_framebuffer);
    glBindFramebuffer (GL_FRAMEBUFFER, this->m_framebuffer);
    // create the main texture
    glGenTextures (1, &this->m_texture);
    // bind the new texture to set settings on it
    glBindTexture (GL_TEXTURE_2D, this->m_texture);
    // give OpenGL an empty image
    allocate (format, textureWidth, textureHeight);
    // label stuff for debugging
#if !NDEBUG
    glObjectLabel (GL_TEXTURE, this->m_texture, -1, this->m_name.c_str ());
#endif /* DEBUG */
    // set filtering parameters, otherwise the texture is not rendered
    if (flags & TextureFlags_ClampUVs) {
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    } else if (flags & TextureFlags_ClampUVsBorder) {
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    } else {
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }

    if (this->m_mipLevels > 1) {
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint> (this->m_mipLevels - 1));
    }

    if (flags & TextureFlags_NoInterpolation) {
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri (
	    GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, this->m_mipLevels > 1 ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST
	);
    } else {
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (
	    GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, this->m_mipLevels > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR
	);
    }

    glTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, 8.0f);

    // set the texture as the colour attachmend #0
    glFramebufferTexture2D (GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, this->m_texture, 0);
    // finally set the list of draw buffers
    glDrawBuffers (1, drawBuffers);

    // ensure first framebuffer is okay
    if (glCheckFramebufferStatus (GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
	sLog.exception ("Framebuffers are not properly set: ", this->m_name, " texture ", textureWidth, "x", textureHeight,
	               " real ", realWidth, "x", realHeight, " status ", glCheckFramebufferStatus (GL_FRAMEBUFFER));
    }

    // Layer framebuffers must start transparent. The scene clear color is often opaque,
    // and using it here makes empty layer areas render as solid rectangles.
    GLfloat previousClearColor[4] = {};
    glGetFloatv (GL_COLOR_CLEAR_VALUE, previousClearColor);
    glClearColor (0.0f, 0.0f, 0.0f, this->m_mipLevels > 1 ? 1.0f : 0.0f);
    glClear (GL_COLOR_BUFFER_BIT);
    glClearColor (previousClearColor[0], previousClearColor[1], previousClearColor[2], previousClearColor[3]);
    if (this->m_mipLevels > 1) {
	glBindTexture (GL_TEXTURE_2D, this->m_texture);
	glGenerateMipmap (GL_TEXTURE_2D);
    }

    this->m_resolution = { textureWidth, textureHeight, realWidth, realHeight };

    // create the textureframe entries
    const auto frame = std::make_shared<Frame> ();

    frame->frameNumber = 0;
    frame->frametime = 0;
    frame->height1 = textureHeight;
    frame->height2 = realHeight;
    frame->width1 = textureWidth;
    frame->width2 = realWidth;
    frame->x = 0;
    frame->y = 0;

    this->m_frames.push_back (frame);
}

CFBO::~CFBO () {
    // free opengl texture and framebuffer
    glDeleteTextures (1, &this->m_texture);
    glDeleteFramebuffers (1, &this->m_framebuffer);
}

void CFBO::resize (uint32_t width, uint32_t height) {
    width = clampToTextureLimit (width);
    height = clampToTextureLimit (height);
    glBindTexture (GL_TEXTURE_2D, this->m_texture);
    allocate (this->m_format, width, height);

    // in place: the passes' resolution uniforms point at it
    this->m_resolution = { width, height, width, height };
    for (const auto& frame : this->m_frames) {
	frame->width1 = frame->width2 = static_cast<float> (width);
	frame->height1 = frame->height2 = static_cast<float> (height);
    }

    GLfloat previousClearColor[4] = {};
    glGetFloatv (GL_COLOR_CLEAR_VALUE, previousClearColor);
    // the caller goes on drawing into what it had bound (a text whose size changed)
    GLint previousDraw = 0, previousRead = 0;
    glGetIntegerv (GL_DRAW_FRAMEBUFFER_BINDING, &previousDraw);
    glGetIntegerv (GL_READ_FRAMEBUFFER_BINDING, &previousRead);
    glBindFramebuffer (GL_FRAMEBUFFER, this->m_framebuffer);
    glColorMask (true, true, true, true);
    glClearColor (0.0f, 0.0f, 0.0f, this->m_mipLevels > 1 ? 1.0f : 0.0f);
    glClear (GL_COLOR_BUFFER_BIT);
    glClearColor (previousClearColor[0], previousClearColor[1], previousClearColor[2], previousClearColor[3]);
    glBindFramebuffer (GL_DRAW_FRAMEBUFFER, previousDraw);
    glBindFramebuffer (GL_READ_FRAMEBUFFER, previousRead);
    if (this->m_mipLevels > 1) {
	this->m_mipLevels = mipCountFor (width, height);
	glBindTexture (GL_TEXTURE_2D, this->m_texture);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint> (this->m_mipLevels - 1));
	glGenerateMipmap (GL_TEXTURE_2D);
    }
}

void CFBO::generateMipmaps () const {
    if (this->m_mipLevels <= 1) {
	return;
    }
    GLint prevTex = 0;
    glGetIntegerv (GL_TEXTURE_BINDING_2D, &prevTex);
    glBindTexture (GL_TEXTURE_2D, this->m_texture);
    glGenerateMipmap (GL_TEXTURE_2D);
    glBindTexture (GL_TEXTURE_2D, prevTex);
}

void CFBO::swap (CFBO& other) {
    std::swap (this->m_framebuffer, other.m_framebuffer);
    std::swap (this->m_depthbuffer, other.m_depthbuffer);
    std::swap (this->m_texture, other.m_texture);
    std::swap (this->m_format, other.m_format);
    std::swap (this->m_resolution, other.m_resolution);
    std::swap (this->m_frames, other.m_frames);
    std::swap (this->m_mipLevels, other.m_mipLevels);
}

const std::string& CFBO::getName () const { return this->m_name; }

const float& CFBO::getScale () const { return this->m_scale; }

TextureFormat CFBO::getFormat () const { return this->m_format; }

uint32_t CFBO::getFlags () const { return this->m_flags; }

float CFBO::getMipMapInfo () const { return static_cast<float> (this->m_mipLevels); }

GLuint CFBO::getFramebuffer () const { return this->m_framebuffer; }

GLuint CFBO::getDepthbuffer () const { return this->m_depthbuffer; }

GLuint CFBO::getTextureID (uint32_t imageIndex) const { return this->m_texture; }

uint32_t CFBO::getTextureWidth (uint32_t imageIndex) const { return this->m_resolution.x; }

uint32_t CFBO::getTextureHeight (uint32_t imageIndex) const { return this->m_resolution.y; }

uint32_t CFBO::getRealWidth () const { return this->m_resolution.z; }

uint32_t CFBO::getRealHeight () const { return this->m_resolution.w; }

const std::vector<FrameSharedPtr>& CFBO::getFrames () const { return this->m_frames; }

const glm::vec4* CFBO::getResolution () const { return &this->m_resolution; }

bool CFBO::isAnimated () const { return false; }

uint32_t CFBO::getSpritesheetCols () const {
    return 0; // FBOs don't have spritesheets
}

uint32_t CFBO::getSpritesheetRows () const {
    return 0; // FBOs don't have spritesheets
}

uint32_t CFBO::getSpritesheetFrames () const {
    return 0; // FBOs don't have spritesheets
}

float CFBO::getSpritesheetDuration () const {
    return 0.0f; // FBOs don't have spritesheets
}

void CFBO::incrementUsageCount () const { }
void CFBO::decrementUsageCount () const { }
void CFBO::update () const { }
// FBOs are always ready
bool CFBO::isReady () const { return true; }