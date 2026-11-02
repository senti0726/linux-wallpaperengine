#include "WPSchemeHandler.h"
#include "WallpaperEngine/Assets/AssetLoadException.h"
#include <algorithm>
#include <iostream>
#include <iterator>
#include <sstream>

#include "MimeTypes.h"
#include "include/cef_parser.h"

#include "WallpaperEngine/Data/Model/Project.h"

using namespace WallpaperEngine::WebBrowser::CEF;

WPSchemeHandler::WPSchemeHandler (const Project& project) :
    m_project (project), m_assetLoader (*this->m_project.assetLocator) { }

bool WPSchemeHandler::Open (CefRefPtr<CefRequest> request, bool& handle_request, CefRefPtr<CefCallback> callback) {
    DCHECK (!CefCurrentlyOn (TID_UI) && !CefCurrentlyOn (TID_IO));

#if !NDEBUG
    std::cout << "Processing request for path " << request->GetURL ().c_str () << std::endl;
#endif
    // url contains the full path, we need to get rid of the protocol
    // otherwise files won't be found
    CefURLParts parts;

    // url parsing is a must
    if (!CefParseURL (request->GetURL (), parts)) {
	return false;
    }

    const std::string host = CefString (&parts.host);
    const std::string path = CefString (&parts.path);

    const std::string file = path.substr (1);

    try {
	// try to read the file on the current container, if the file doesn't exists
	// an exception will be thrown
	if (const char* mime = MimeTypes::getType (file.c_str ()); !mime) {
	    this->m_mimeType = "application/octet+stream";
	} else {
	    this->m_mimeType = mime;
	}

	this->m_contents = this->m_assetLoader.read (file);

	// Wallpaper Engine's page API has to exist before the page's own scripts run (they test
	// for window.wallpaperRegisterAudioListener while parsing), so html gets a stub in front.
	// The browser side feeds window.__weAudio and calls the property listener (CWeb).
	if (this->m_contents && this->m_mimeType == "text/html") {
	    std::string html ((std::istreambuf_iterator<char> (*this->m_contents)), std::istreambuf_iterator<char> ());
	    static const std::string stub = "<script>(function(){var w=window;"
		"w.wallpaperRegisterAudioListener=function(cb){w.__weAudio=cb;};"
		"w.wallpaperRegisterMediaStatusListener=w.wallpaperRegisterMediaStatusListener||function(){};"
		"w.wallpaperRegisterMediaPropertiesListener=w.wallpaperRegisterMediaPropertiesListener||function(){};"
		"w.wallpaperRegisterMediaThumbnailListener=w.wallpaperRegisterMediaThumbnailListener||function(){};"
		"w.wallpaperRegisterMediaPlaybackListener=w.wallpaperRegisterMediaPlaybackListener||function(){};"
		"w.wallpaperRegisterMediaTimelineListener=w.wallpaperRegisterMediaTimelineListener||function(){};"
		"})();</script>";
	    std::string lower = html.substr (0, std::min<size_t> (html.size (), 4096));
	    std::ranges::transform (lower, lower.begin (), ::tolower);
	    size_t at = 0;
	    if (const size_t head = lower.find ("<head"); head != std::string::npos) {
		at = lower.find ('>', head);
		at = at == std::string::npos ? 0 : at + 1;
	    } else if (const size_t doctype = lower.find ("<!doctype"); doctype != std::string::npos) {
		at = lower.find ('>', doctype);
		at = at == std::string::npos ? 0 : at + 1;
	    }
	    html.insert (at, stub);
	    this->m_contents = std::make_shared<std::istringstream> (html);
	}
	callback->Continue ();
    } catch (AssetLoadException&) {
#if !NDEBUG
	std::cout << "Cannot read file " << file << std::endl;
#endif
    }

    handle_request = true;

    return true;
}

void WPSchemeHandler::GetResponseHeaders (
    CefRefPtr<CefResponse> response, int64_t& response_length, CefString& redirectUrl
) {
    CEF_REQUIRE_IO_THREAD ();

    if (!this->m_contents) {
	response->SetError (ERR_FILE_NOT_FOUND);
	response->SetStatus (404);
	response_length = 0;
	return;
    }

    response->SetMimeType (this->m_mimeType);
    response->SetStatus (200);

    // signals an unknown-length file
    response_length = -1;
}

void WPSchemeHandler::Cancel () { CEF_REQUIRE_IO_THREAD (); }

bool WPSchemeHandler::Read (
    void* data_out, int bytes_to_read, int& bytes_read, CefRefPtr<CefResourceReadCallback> callback
) {
    DCHECK (!CefCurrentlyOn (TID_UI) && !CefCurrentlyOn (TID_IO));

    bytes_read = 0;

    if (this->m_contents->eof ()) {
	return false;
    }

    try {
	this->m_contents->read (static_cast<std::istream::char_type*> (data_out), bytes_to_read);
    } catch (std::ios::failure&) {
	bytes_read = -1;
	return false;
    }

    bytes_read = this->m_contents->gcount ();

    return true;
}