#pragma once

#include <string>

#include "include/cef_client.h"
#include "include/cef_display_handler.h"
#include "include/cef_load_handler.h"

namespace WallpaperEngine::WebBrowser::CEF {
// *************************************************************************
//! \brief Provide access to browser-instance-specific callbacks. A single
//! CefClient instance can be shared among any number of browsers.
// *************************************************************************
class BrowserClient : public CefClient, public CefLoadHandler, public CefDisplayHandler {
public:
    explicit BrowserClient (CefRefPtr<CefRenderHandler> ptr, std::string onLoadScript = "");

    [[nodiscard]] CefRefPtr<CefRenderHandler> GetRenderHandler () override;
    [[nodiscard]] CefRefPtr<CefLoadHandler> GetLoadHandler () override { return this; }
    [[nodiscard]] CefRefPtr<CefDisplayHandler> GetDisplayHandler () override { return this; }

    /** The page's console (errors, warnings, logs) goes to the fork's log */
    bool OnConsoleMessage (
	CefRefPtr<CefBrowser> browser, cef_log_severity_t level, const CefString& message, const CefString& source,
	int line
    ) override;

    /** Wallpaper Engine hands the page its properties once it has loaded */
    void OnLoadEnd (CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int httpStatusCode) override;

    CefRefPtr<CefRenderHandler> m_renderHandler = nullptr;
    std::string m_onLoadScript;
    bool m_loaded = false;

    IMPLEMENT_REFCOUNTING (BrowserClient);
};
} // namespace WallpaperEngine::WebBrowser::CEF
