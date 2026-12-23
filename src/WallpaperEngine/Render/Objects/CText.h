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
    static GLuint linkProgram (const char* vertex, const char* fragment);
    bool buildProgram (const std::string& fragment);
    // copies the bound framebuffer into m_backdrop for a colorBlendMode other than normal
    // (its part under a quad of the given half size; texture unit 1). Returns the viewport
    glm::ivec4 snapshotBackdrop (const glm::mat4& screen, const glm::vec2& half);
    void uploadQuadVertices ();

    // setup() helpers (kept small to keep the setup flow linear).
    bool initFreeType ();
    bool loadEmbeddedFont (const std::string& path);
    /** a script set thisLayer.font: swap m_ftFace, keep the old one if the new font can't load */
    void switchFont (const std::string& path);
    bool loadSystemFont ();
    /** where `anchor` moves the text so it stays at its screen edge in a cropped scene (y down, scene units) */
    [[nodiscard]] glm::vec2 anchorShift (float sceneWidth, float sceneHeight) const;
    /** the text's size in points at 300 dpi */
    [[nodiscard]] float pointSize () const;
    void applyFontSize (FT_Face face) const;

    /** one glyph as harfbuzz placed it, texels, y up from the line's baseline */
    struct ShapedGlyph {
	FT_Face face = nullptr;
	unsigned int index = 0;
	/** which code point of the line it comes from */
	size_t cluster = 0;
	int pen = 0;
	glm::ivec2 offset = { 0, 0 };
	glm::ivec2 min = { 0, 0 }, max = { 0, 0 };
    };
    struct ShapedLine {
	std::vector<ShapedGlyph> glyphs;
	/** the glyphs' box, the line's start and baseline included */
	glm::ivec2 min = { 0, 0 }, max = { 0, 0 };
    };
    ShapedLine shapeLine (const std::u32string& line);
    /** the lines WE draws: broken at "\n" and by limitwidth, cut by limitrows */
    std::vector<ShapedLine> layoutLines (const std::string& text);
    void initScriptLayer ();

    /** draws the text into m_layerSource and the effect layer onto the scene (only into its composite if hidden) */
    void renderThroughEffects (
	const glm::vec4& color, const glm::vec4& shadowColor, float shiftX, const glm::mat4& bufferToScreen, bool hidden
    );
    /** the screen behind the text with alpha 0, then the glyphs, into a buffer of layerBufferSize () */
    void drawIntoBuffer (
	const CFBO& buffer, const glm::vec4& color, const glm::vec4& shadowColor, const glm::mat4& bufferToScreen
    );
    void applyTextStyle (
	std::vector<uint8_t>& pixels, int& width, int& height, std::vector<uint8_t>& shadowPixels,
	std::vector<uint8_t>& outlinePixels
    ) const;
    /** set when the effects run as passes, on a buffer the size of WE's own text buffer */
    bool m_effectPasses = false;
    std::unique_ptr<CImage> m_effectLayer;
    std::shared_ptr<CFBO> m_layerSource;
    /** _rt_imageLayerComposite_<id>_a of a text without effects that another layer samples */
    std::shared_ptr<CFBO> m_composite;
    /** the centre of WE's text buffer below the origin, texels (0 for a vertically centred text) */
    float m_bufferOffset = 0.0f;
    [[nodiscard]] glm::ivec2 layerBufferSize () const;
    /** the outline's width in raster texels, 0 without one */
    [[nodiscard]] float outlineWidth () const;
    void setStyleUniforms (const glm::vec4& color, const glm::vec4& shadowColor) const;

    const Text& m_text;
    std::string m_lastRenderedText;
    float m_lastPointSize = 0.0f;
    float m_lastMaxWidth = 0.0f;
    bool m_lastBlur = false;
    float m_lastBlurSize = 0.0f;
    float m_lastOutline = 0.0f;
    bool m_lastDropShadow = false;
    float m_lastDropShadowSize = 0.0f;
    glm::vec2 m_lastDropShadowOffset = { 0.0f, 0.0f };
    Scripting::ScriptLayerHandle m_layerHandle = Scripting::kInvalidLayerHandle;

    FT_Library m_ftLibrary = nullptr;
    FT_Face m_ftFace = nullptr;
    /** fallbacks for code points the scene's font lacks, in kFallbackFonts' order, each loaded on first need */
    std::vector<FT_Face> m_fallbackFaces;
    FT_Face loadFallback (size_t index) const;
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
    GLint m_uOutlineColor = -1;
    GLint m_uTexture = -1;
    // colorBlendMode the program was built for, and the framebuffer copy it blends against
    int m_programBlendMode = 0;
    bool m_blendActive = false;
    GLuint m_backdrop = 0;
    GLuint m_backdropProgram = 0;
    glm::ivec2 m_backdropSize = { 0, 0 };
    GLint m_uBackdrop = -1;
    GLint m_uViewport = -1;

    glm::ivec2 m_textureSize = { 0, 0 };
    glm::vec2 m_quadSize = { 0.0f, 0.0f };
    DynamicValue m_scriptSize = DynamicValue (glm::vec2 (0.0f));
    float m_inkWidth = 0.0f;
    float m_verticalOffset = 0.0f;
    /** WE's text buffer height before padding */
    float m_weBufferHeight = 0.0f;

    bool m_valid = false;
};
} // namespace WallpaperEngine::Render::Objects
