// This code is a modification of the original projects that can be found at
// https://github.com/if1live/cef-gl-example
// https://github.com/andmcgregor/cefgui
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include "CWeb.h"
#include "WallpaperEngine/WebBrowser/CEF/WPSchemeHandlerFactory.h"

#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Data/Model/Wallpaper.h"

using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Render::Wallpapers;

using namespace WallpaperEngine::WebBrowser;
using namespace WallpaperEngine::WebBrowser::CEF;

CWeb::CWeb (
    const Wallpaper& wallpaper, RenderContext& context, AudioContext& audioContext, WebBrowserContext& browserContext,
    const WallpaperState::TextureUVsScaling& scalingMode, const uint32_t& clampMode
) : CWallpaper (wallpaper, context, audioContext, scalingMode, clampMode), m_browserContext (browserContext) {
    // setup framebuffers
    this->setupFramebuffers ();

    CefWindowInfo window_info;
    window_info.SetAsWindowless (0);
    // the page's frames stay on the GPU (dmabuf, RenderHandler::OnAcceleratedPaint); the CPU
    // copy (OnPaint) cost a 33 MB read back and upload per 4K frame. LWPE_WEB_SOFTWARE=1: the old way
    const char* software = std::getenv ("LWPE_WEB_SOFTWARE");
    window_info.shared_texture_enabled = !(software && *software && std::string (software) != "0");

    this->m_renderHandler = new WebBrowser::CEF::RenderHandler (this);

    CefBrowserSettings browserSettings;
    // documentaion says that 60 fps is maximum value
    browserSettings.windowless_frame_rate = std::max (60, context.getApp ().getContext ().settings.render.maximumFPS);

    // Wallpaper Engine calls the page's property listener once it has loaded: the user's
    // properties (from --web-properties, which `wallpaper web` writes: the project's values,
    // a preset's, the user's), then the general ones (fps)
    const auto& settings = context.getApp ().getContext ().settings;
    std::string onLoad;
    if (!settings.render.webProperties.empty ()) {
	std::ifstream in (settings.render.webProperties);
	std::string props ((std::istreambuf_iterator<char> (in)), std::istreambuf_iterator<char> ());
	if (props.empty ()) {
	    props = "{}";
	}
	std::stringstream js;
	js << "(function(){var p=" << props << ",n=0;function go(){var l=window.wallpaperPropertyListener;"
	   << "if(l){try{if(l.applyUserProperties)l.applyUserProperties(p);}catch(e){console.error(e);}"
	   << "try{if(l.applyGeneralProperties)l.applyGeneralProperties({fps:" << settings.render.maximumFPS
	   << "});}catch(e){console.error(e);}return;}if(++n<50)setTimeout(go,100);}go();})();";
	onLoad = js.str ();
    }

    this->m_client = new WebBrowser::CEF::BrowserClient (m_renderHandler, onLoad);
    // use the custom scheme for the wallpaper's files
    const std::string htmlURL = WPSchemeHandlerFactory::generateSchemeName (this->getWeb ().project.workshopId)
	+ "://root/" + this->getWeb ().filename;
    this->m_browser
	= CefBrowserHost::CreateBrowserSync (window_info, this->m_client, htmlURL, browserSettings, nullptr, nullptr);
}

void CWeb::setSize (const int width, const int height) {
    this->m_width = width > 0 ? width : this->m_width;
    this->m_height = height > 0 ? height : this->m_height;

    // do not refresh the texture if any of the sizes are invalid
    if (this->m_width <= 0 || this->m_height <= 0) {
	return;
    }

    // reconfigure the texture
    glBindTexture (GL_TEXTURE_2D, this->getWallpaperTexture ());
    glTexImage2D (
	GL_TEXTURE_2D, 0, GL_RGBA8, this->getWidth (), this->getHeight (), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr
    );

    // Notify cef that it was resized(maybe it's not even needed)
    this->m_browser->GetHost ()->WasResized ();
}

void CWeb::renderFrame (const glm::ivec4& vp) {
    // A recording is the size --window asks for, whatever window the compositor gave us (cage's
    // headless output is 1280x720): the page followed the window while the recorder read a
    // --window sized buffer, and the frames came out sheared into tiles
    glm::ivec4 viewport = vp;
    const auto& settings = this->getContext ().getApp ().getContext ().settings;
    if (settings.recording.record && settings.render.window.geometry.z > 0 && settings.render.window.geometry.w > 0) {
	viewport = { 0, 0, settings.render.window.geometry.z, settings.render.window.geometry.w };
    }

    // ensure the viewport matches the window size, and resize if needed
    if (viewport.z != this->getWidth () || viewport.w != this->getHeight ()) {
	this->setSize (viewport.z, viewport.w);
    }

    // ensure the virtual mouse position is up to date
    this->updateMouse (viewport);
    this->updateAudio ();
    // use the scene's framebuffer by default
    glBindFramebuffer (GL_FRAMEBUFFER, this->getWallpaperFramebuffer ());
    // ensure we render over the whole framebuffer
    glViewport (0, 0, this->getWidth (), this->getHeight ());

    // Cef processes all messages, including OnPaint, which renders frame
    // If there is no OnPaint in message loop, we will not update(render) frame
    //  This means some frames will not have OnPaint call in cef messageLoop
    //  Because of that glClear will result in flickering on higher fps
    //  Do not use glClear until some method to control rendering with cef is supported
    // We might actually try to use cef to execute javascript, and not using off-screen rendering at all
    // But for now let it be like this
    //  glClear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    CefDoMessageLoopWork ();
}

void CWeb::updateMouse (const glm::ivec4& viewport) {
    // update virtual mouse position first
    auto& input = this->getContext ().getInputContext ().getMouseInput ();

    const glm::dvec2 position = input.position ();
    const auto leftClick = input.leftClick ();
    const auto rightClick = input.rightClick ();

    CefMouseEvent evt;
    // Set mouse current position. Maybe clamps are not needed
    evt.x = std::clamp (static_cast<int> (position.x - viewport.x), 0, viewport.z);
    // Convert from OpenGL coordinates (Y=0 at bottom) to CEF coordinates (Y=0 at top)
    evt.y = viewport.w - std::clamp (static_cast<int> (position.y - viewport.y), 0, viewport.w);
    // Send mouse position to cef
    this->m_browser->GetHost ()->SendMouseMoveEvent (evt, false);

    // TODO: ANY OTHER MOUSE EVENTS TO SEND?
    if (leftClick != this->m_leftClick) {
	this->m_browser->GetHost ()->SendMouseClickEvent (
	    evt, CefBrowserHost::MouseButtonType::MBT_LEFT,
	    leftClick == WallpaperEngine::Input::MouseClickStatus::Released, 1
	);
    }

    if (rightClick != this->m_rightClick) {
	this->m_browser->GetHost ()->SendMouseClickEvent (
	    evt, CefBrowserHost::MouseButtonType::MBT_RIGHT,
	    rightClick == WallpaperEngine::Input::MouseClickStatus::Released, 1
	);
    }

    this->m_leftClick = leftClick;
    this->m_rightClick = rightClick;
}

void CWeb::updateAudio () {
    // WE calls a registered audio listener ~30 times a second with 128 values: 64 bands of the
    // left channel, then 64 of the right. The recorder is mono, so both halves are the same.
    if (!this->m_client || !this->m_client->m_loaded) {
	return;
    }
    const auto now = std::chrono::steady_clock::now ();
    if (now - this->m_lastAudio < std::chrono::milliseconds (33)) {
	return;
    }
    this->m_lastAudio = now;
    const auto& audio = this->getAudioContext ().getRecorder ().audio64;
    bool silent = true;
    for (const float v : audio) {
	silent = silent && v == 0.0f;
    }
    // silence once, then nothing until there is sound again
    if (silent && this->m_audioSilent) {
	return;
    }
    this->m_audioSilent = silent;
    std::stringstream js;
    js.precision (4);
    js << "window.__weAudio&&window.__weAudio([";
    for (int half = 0; half < 2; half++) {
	for (int i = 0; i < 64; i++) {
	    js << (half || i ? "," : "") << audio[i];
	}
    }
    js << "]);";
    const auto frame = this->m_browser->GetMainFrame ();
    if (frame) {
	frame->ExecuteJavaScript (js.str (), "", 0);
    }
}

CWeb::~CWeb () {
    CefDoMessageLoopWork ();
    this->m_browser->GetHost ()->CloseBrowser (true);

    delete this->m_renderHandler;
}
