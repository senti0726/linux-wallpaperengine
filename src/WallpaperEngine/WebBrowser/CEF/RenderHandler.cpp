#include "RenderHandler.h"

#include <algorithm>
#include <vector>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <libdrm/drm_fourcc.h>

#include "WallpaperEngine/Logging/Log.h"

using namespace WallpaperEngine::WebBrowser::CEF;

RenderHandler::RenderHandler (WallpaperEngine::Render::Wallpapers::CWeb* webdata) : m_webdata (webdata) { }

// Required by CEF
void RenderHandler::GetViewRect (CefRefPtr<CefBrowser> browser, CefRect& rect) {
    rect = CefRect (0, 0, this->m_webdata->getWidth (), this->m_webdata->getHeight ());
}

// Will be executed in CEF message loop
void RenderHandler::OnPaint (
    CefRefPtr<CefBrowser> browser, PaintElementType type, const RectList& dirtyRects, const void* buffer,
    const int width, const int height
) {
    glActiveTexture (GL_TEXTURE0);
    glBindTexture (GL_TEXTURE_2D, this->texture ());
    glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, buffer);
    glBindTexture (GL_TEXTURE_2D, 0);
}

int RenderHandler::getWidth () const { return this->m_webdata->getWidth (); }

int RenderHandler::getHeight () const { return this->m_webdata->getHeight (); }

GLuint RenderHandler::texture () const { return this->m_webdata->getWallpaperTexture (); }
void RenderHandler::OnAcceleratedPaint (
    CefRefPtr<CefBrowser> browser, PaintElementType type, const RectList& dirtyRects,
    const CefAcceleratedPaintInfo& info
) {
    if (type != PET_VIEW || !this->m_acceleratedOk) {
	return;
    }

    static auto createImage = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC> (eglGetProcAddress ("eglCreateImageKHR"));
    static auto destroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC> (eglGetProcAddress ("eglDestroyImageKHR"));
    // (gl2ext.h clashes with GLEW, so the one entry point is typed here)
    using TargetTexture = void (*) (GLenum target, void* image);
    static auto targetTexture
	= reinterpret_cast<TargetTexture> (eglGetProcAddress ("glEGLImageTargetTexture2DOES"));
    const EGLDisplay display = eglGetCurrentDisplay ();

    const int width = info.extra.coded_size.width;
    const int height = info.extra.coded_size.height;

    if (!createImage || !destroyImage || !targetTexture || display == EGL_NO_DISPLAY || info.plane_count < 1
	|| width <= 0 || height <= 0) {
	sLog.error ("web: shared textures unavailable (no EGL dmabuf import), the page will stay blank");
	this->m_acceleratedOk = false;
	return;
    }

    const uint32_t fourcc = info.format == CEF_COLOR_TYPE_RGBA_8888 ? DRM_FORMAT_ABGR8888 : DRM_FORMAT_ARGB8888;
    std::vector<EGLint> attribs = { EGL_WIDTH, width, EGL_HEIGHT, height, EGL_LINUX_DRM_FOURCC_EXT,
				    static_cast<EGLint> (fourcc) };
    static const EGLint fdKeys[] = { EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE2_FD_EXT,
				     EGL_DMA_BUF_PLANE3_FD_EXT };
    static const EGLint offsetKeys[] = { EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT,
					 EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT };
    static const EGLint pitchKeys[] = { EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT,
					EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT };
    static const EGLint modLoKeys[] = { EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT,
					EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT };
    static const EGLint modHiKeys[] = { EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT,
					EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT };

    for (int i = 0; i < std::min (info.plane_count, 4); i++) {
	attribs.insert (attribs.end (), { fdKeys[i], info.planes[i].fd, offsetKeys[i],
					  static_cast<EGLint> (info.planes[i].offset), pitchKeys[i],
					  static_cast<EGLint> (info.planes[i].stride) });
	if (info.modifier != DRM_FORMAT_MOD_INVALID) {
	    attribs.insert (attribs.end (), { modLoKeys[i], static_cast<EGLint> (info.modifier & 0xffffffff),
					      modHiKeys[i], static_cast<EGLint> (info.modifier >> 32) });
	}
    }
    attribs.push_back (EGL_NONE);

    const EGLImageKHR image = createImage (display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attribs.data ());
    if (image == EGL_NO_IMAGE_KHR) {
	sLog.error ("web: eglCreateImageKHR failed on CEF's dmabuf (0x", std::hex, eglGetError (), std::dec,
		    "), the page will stay blank; LWPE_WEB_SOFTWARE=1 uses the CPU copy");
	this->m_acceleratedOk = false;
	return;
    }

    if (!this->m_importTexture) {
	glGenTextures (1, &this->m_importTexture);
	glGenFramebuffers (1, &this->m_readFBO);
	glGenFramebuffers (1, &this->m_drawFBO);
    }

    GLint previousRead = 0, previousDraw = 0;
    glGetIntegerv (GL_READ_FRAMEBUFFER_BINDING, &previousRead);
    glGetIntegerv (GL_DRAW_FRAMEBUFFER_BINDING, &previousDraw);

    glBindTexture (GL_TEXTURE_2D, this->m_importTexture);
    targetTexture (GL_TEXTURE_2D, image);

    // the destination keeps the view's size; the frame can be larger (coded size) than what shows
    const int dstWidth = this->getWidth ();
    const int dstHeight = this->getHeight ();
    const int srcWidth = info.extra.visible_rect.width > 0 ? info.extra.visible_rect.width : width;
    const int srcHeight = info.extra.visible_rect.height > 0 ? info.extra.visible_rect.height : height;
    const int srcX = info.extra.visible_rect.x;
    const int srcY = info.extra.visible_rect.y;

    glBindFramebuffer (GL_READ_FRAMEBUFFER, this->m_readFBO);
    glFramebufferTexture2D (GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, this->m_importTexture, 0);
    glBindFramebuffer (GL_DRAW_FRAMEBUFFER, this->m_drawFBO);
    glFramebufferTexture2D (GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, this->texture (), 0);
    // OnPaint uploaded the CPU buffer top row first, so the texture's row 0 is the page's top:
    // the dmabuf is laid out the same way, a straight copy keeps that
    glBlitFramebuffer (
	srcX, srcY, srcX + srcWidth, srcY + srcHeight, 0, 0, dstWidth, dstHeight, GL_COLOR_BUFFER_BIT, GL_LINEAR
    );
    glFramebufferTexture2D (GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);

    glBindFramebuffer (GL_READ_FRAMEBUFFER, previousRead);
    glBindFramebuffer (GL_DRAW_FRAMEBUFFER, previousDraw);
    glBindTexture (GL_TEXTURE_2D, 0);
    destroyImage (display, image);
}
