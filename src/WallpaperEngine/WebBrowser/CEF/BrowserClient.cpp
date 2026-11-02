#include "BrowserClient.h"

#include "WallpaperEngine/Logging/Log.h"

using namespace WallpaperEngine::WebBrowser::CEF;

BrowserClient::BrowserClient (CefRefPtr<CefRenderHandler> ptr, std::string onLoadScript) :
    m_renderHandler (std::move (ptr)), m_onLoadScript (std::move (onLoadScript)) { }

CefRefPtr<CefRenderHandler> BrowserClient::GetRenderHandler () { return m_renderHandler; }

void BrowserClient::OnLoadEnd (CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int httpStatusCode) {
    if (!frame->IsMain ()) {
	return;
    }

    this->m_loaded = true;

    if (!this->m_onLoadScript.empty ()) {
	frame->ExecuteJavaScript (this->m_onLoadScript, frame->GetURL (), 0);
    }
}

bool BrowserClient::OnConsoleMessage (
    CefRefPtr<CefBrowser> browser, cef_log_severity_t level, const CefString& message, const CefString& source,
    int line
) {
    sLog.out ("web console: ", message.ToString (), " (", source.ToString (), ":", line, ")");
    return true;
}
