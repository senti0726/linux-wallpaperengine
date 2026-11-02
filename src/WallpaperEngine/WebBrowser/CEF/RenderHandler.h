#pragma once

#include "WallpaperEngine/Render/Wallpapers/CWeb.h"
#include "include/cef_browser.h"

namespace WallpaperEngine::Render::Wallpapers {
class CWeb;
}

namespace WallpaperEngine::WebBrowser::CEF {
// *************************************************************************
//! \brief Private implementation to handle CEF events to draw the web page.
// *************************************************************************
class RenderHandler : public CefRenderHandler {
public:
    explicit RenderHandler (WallpaperEngine::Render::Wallpapers::CWeb* webdata);

    //! \brief
    ~RenderHandler () override = default;

    //! \brief CefRenderHandler interface
    void GetViewRect (CefRefPtr<CefBrowser> browser, CefRect& rect) override;

    //! \brief CefRenderHandler interface
    //! Update the OpenGL texture.
    void OnPaint (
	CefRefPtr<CefBrowser> browser, PaintElementType type, const RectList& dirtyRects, const void* buffer, int width,
	int height
    ) override;

    //! \brief CefRenderHandler interface (CefWindowInfo::shared_texture_enabled)
    //! The page's frame as a dmabuf: imported through EGL and copied on the GPU, instead of
    //! read back to the CPU and uploaded again (33 MB a frame at 4K)
    void OnAcceleratedPaint (
	CefRefPtr<CefBrowser> browser, PaintElementType type, const RectList& dirtyRects,
	const CefAcceleratedPaintInfo& info
    ) override;

    /** false once a dmabuf import failed: the page is then drawn by OnPaint (needs a new browser) */
    bool m_acceleratedOk = true;

    //! \brief CefBase interface
    IMPLEMENT_REFCOUNTING (RenderHandler);

private:
    WallpaperEngine::Render::Wallpapers::CWeb* m_webdata = nullptr;
    GLuint m_importTexture = 0;
    GLuint m_readFBO = 0;
    GLuint m_drawFBO = 0;

    [[nodiscard]] int getWidth () const;
    [[nodiscard]] int getHeight () const;

    //! \brief Return the OpenGL texture handle
    [[nodiscard]] GLuint texture () const;
};
} // namespace WallpaperEngine::WebBrowser::CEF