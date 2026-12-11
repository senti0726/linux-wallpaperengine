#pragma once

#include <memory>
#include <string>
#include <vector>

#include <GL/glew.h>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

#include "WallpaperEngine/Render/CObject.h"
#include "WallpaperEngine/Scripting/ScriptEngine.h"
#include "WallpaperEngine/Scripting/ScriptableObject.h"

// Forward-declare FreeType types to avoid leaking the header into users.
struct FT_LibraryRec_;
struct FT_FaceRec_;
typedef struct FT_LibraryRec_* FT_Library;
typedef struct FT_FaceRec_* FT_Face;

namespace WallpaperEngine::Render::Wallpapers {
class CScene;
}

namespace WallpaperEngine::Render {
class CFBO;
}

namespace WallpaperEngine::Render::Objects {
using namespace WallpaperEngine::Data::Model;
class CImage;

/**
 * Phase 1 text renderer.
 *
 * Renders static text objects as a single FreeType-rasterized RGBA texture
 * drawn on a textured quad with its own minimal GLSL shader. Does NOT go
 * through CRenderable / materials / passes — Phase 1 does not need effects.
 *
 * Phase 2 (scripted/dynamic text, alignment from properties, effect passes)
 * is intentionally not implemented here. When the scene provides a dynamic
 * `text: { script: "..." }` object this class captures the script source in
 * the data model but renders an empty string — the Wallpaper Engine JS
 * runtime required to evaluate it is out of scope for Phase 1.
 */
class CText final : virtual public CObject, public Scripting::ScriptableObject {
public:
    CText (Wallpapers::CScene& scene, const Text& text);
    ~CText () override;

    void setup () override;
    void render () override;

private:
    // Rebuilds the glyph texture (and matching quad VBO) from the given string.
    // Reuses existing GL handles if already allocated, so this is safe to call
    // every time the rendered text changes.
    void rebuildTextureFrom (const std::string& text);
    void buildShader (int blendMode);
    bool buildProgram (const std::string& fragment);
    // copies the bound framebuffer into m_backdrop for a colorBlendMode other than normal
    void snapshotBackdrop ();
    void uploadQuadVertices ();

    // setup() helpers (kept small to keep the setup flow linear).
    bool initFreeType ();
    bool loadEmbeddedFont (const std::string& path);
    /** a script set thisLayer.font: swap m_ftFace, keep the old one if the new font can't load */
    void switchFont (const std::string& path);
    bool loadSystemFont ();
    unsigned int computeEffectivePixelSize () const;
    void initScriptLayer ();

    // The effects WE runs on the text's buffer that CText draws: a gaussian blur (blur_precise:
    // 3326873240's date and weekday) and pulse (brightness with the music). Both act on a single
    // colour times the glyph coverage, so the blur is done on the coverage when the text changes and
    // the pulse is a colour per frame, with no extra passes. A text with any other effect runs all of them
    // as an image's passes instead (m_effectLayer).
    struct Blur {
	int kernel = 0; // 0 = 13 taps, 1 = 7, 2 = 3 (the KERNEL combo)
	glm::vec2 scale = { 1.0f, 1.0f };
	bool alpha = true;
    };
    struct Pulse {
	int audio = 0; // AUDIOPROCESSING: 0 = a sine over time, 1/2/3 = the spectrum
	int blendMode = 9;
	bool color = true;
	bool alpha = false;
	float speed = 3.0f, phase = 0.0f, amount = 1.0f, power = 1.0f;
	glm::vec2 bounds = { 0.0f, 1.0f };
	float frequencyMin = 0.0f, frequencyMax = 1.0f, audioPower = 1.0f, audioAmount = 1.0f;
	glm::vec2 audioBounds = { 0.5f, 1.0f };
	glm::vec3 tintLow = glm::vec3 (1.0f), tintHigh = glm::vec3 (1.0f);
    };
    // effects/perspective (UV mode): a homography of the text's buffer, which in WE is the line's
    // advance width x (ascender - descender) plus `padding` on each side (2734266359's clock: 526 x 164)
    struct Perspective {
	float top = 0.0f, bottom = 0.0f, left = 0.0f, right = 0.0f;
	bool repeat = true;
    };
    void loadEffects ();
    /** an effect the structs above can't reproduce: all of the text's effects then run as real passes */
    [[nodiscard]] static bool needsPasses (const ImageEffect& effect);
    /** draws the text into m_layerSource and the effect layer onto the scene */
    void renderThroughEffects (const glm::vec4& color, const glm::vec4& shadowColor, float shiftX);
    void perspectiveCoverage (std::vector<uint8_t>& pixels, int& width, int& height);
    void blurCoverage (std::vector<uint8_t>& pixels, int& width, int& height) const;
    void applyTextStyle (
	std::vector<uint8_t>& pixels, int& width, int& height, std::vector<uint8_t>& shadowPixels
    ) const;
    [[nodiscard]] glm::vec4 pulsed (glm::vec4 color) const;
    /** set when the effects run as passes, on a buffer the size of WE's own text buffer */
    bool m_effectPasses = false;
    std::unique_ptr<CImage> m_effectLayer;
    std::shared_ptr<CFBO> m_layerSource;
    /** the centre of WE's text buffer below the origin, texels (0 for a vertically centred text) */
    float m_bufferOffset = 0.0f;
    [[nodiscard]] glm::ivec2 layerBufferSize () const;
    std::vector<Blur> m_blurs;
    std::vector<Perspective> m_perspectives;
    std::vector<Pulse> m_pulses;
    /** the object's scale when it was set up: the raster size follows it, not the per-frame scale
     *  (audio scale scripts change that every frame, and re-rasterizing then would cost a lot) */

    const Text& m_text;
    std::string m_lastRenderedText;
    unsigned int m_lastPixelSize = 0;
    bool m_lastBlur = false;
    float m_lastBlurSize = 0.0f;
    bool m_lastDropShadow = false;
    float m_lastDropShadowSize = 0.0f;
    glm::vec2 m_lastDropShadowOffset = { 0.0f, 0.0f };
    Scripting::ScriptLayerHandle m_layerHandle = Scripting::kInvalidLayerHandle;

    FT_Library m_ftLibrary = nullptr;
    FT_Face m_ftFace = nullptr;
    /** CJK fallback for code points the scene's font lacks, loaded on first need */
    FT_Face m_fallbackFace = nullptr;
    bool m_fallbackTried = false;
    FT_Face faceFor (char32_t cp);
    std::vector<uint8_t> m_fontData;
    std::string m_fontPath;

    GLuint m_texture = 0;
    GLuint m_program = 0;
    GLuint m_vao = 0;
    GLuint m_vbo = 0;

    GLint m_uMVP = -1;
    GLint m_uColor = -1;
    GLint m_uShadowColor = -1;
    GLint m_uTexture = -1;
    // colorBlendMode the program was built for, and the framebuffer copy it blends against
    int m_programBlendMode = 0;
    bool m_blendActive = false;
    GLuint m_backdrop = 0;
    glm::ivec2 m_backdropSize = { 0, 0 };
    GLint m_uBackdrop = -1;
    GLint m_uViewport = -1;

    glm::ivec2 m_textureSize = { 0, 0 };
    glm::vec2 m_quadSize = { 0.0f, 0.0f };
    DynamicValue m_scriptSize = DynamicValue (glm::vec2 (0.0f));
    float m_inkWidth = 0.0f;
    float m_verticalOffset = 0.0f;
    /** WE's text buffer height before padding (perspectiveCoverage) */
    float m_weBufferHeight = 0.0f;

    bool m_valid = false;
};
} // namespace WallpaperEngine::Render::Objects
