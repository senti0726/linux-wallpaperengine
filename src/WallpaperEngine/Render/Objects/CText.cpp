#include "CText.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "WallpaperEngine/Audio/AudioContext.h"
#include "WallpaperEngine/Audio/Drivers/Recorders/PlaybackRecorder.h"
#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/Effect.h"
#include "WallpaperEngine/Data/Model/Material.h"
#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Data/Model/UserSetting.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/CFBO.h"
#include "WallpaperEngine/Render/Camera.h"
#include "WallpaperEngine/Render/Objects/CImage.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"
#include "WallpaperEngine/Scripting/ScriptEngine.h"

using namespace WallpaperEngine::Render::Objects;

namespace {
// TODO: Phase 2 – load font from wallpaper's materials/fonts/ using AssetLocator
// Phase 1 uses a system font instead of the font shipped by the wallpaper.
// Wallpaper Engine bundles .ttf files in `materials/fonts/`; wiring those in
// is deferred to Phase 2 along with dynamic/scripted text.
const std::vector<std::string> kFontCandidates = {
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/usr/share/fonts/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
};

const char* kVertexShader = R"glsl(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
uniform mat4 uMVP;
out vec2 vUV;
void main() {
    vUV = aUV;
    gl_Position = uMVP * vec4(aPos, 0.0, 1.0);
}
)glsl";

// the text colour; BLENDED() turns it into the colour GL's src-alpha blend should mix in
const char* kFragmentShader = R"glsl(
in vec2 vUV;
uniform sampler2D uTexture;
uniform vec4 uColor;
uniform vec4 uShadowColor;
out vec4 FragColor;
void main() {
    vec2 cov = texture(uTexture, vUV).rg;
    if (uShadowColor.a <= 0.0) {
        FragColor = vec4(BLENDED(uColor.rgb), uColor.a * cov.r);
        return;
    }
    float fgAlpha = uColor.a * cov.r;
    float shAlpha = clamp(uShadowColor.a * cov.g, 0.0, 1.0) * uColor.a;
    float outAlpha = fgAlpha + shAlpha * (1.0 - fgAlpha);
    vec3 outRGB = (uColor.rgb * fgAlpha + uShadowColor.rgb * shAlpha * (1.0 - fgAlpha)) / max(outAlpha, 1e-6);
    FragColor = vec4(BLENDED(outRGB), outAlpha);
}
)glsl";

// colorBlendMode on text (3351179520's title: 11, overlay). WE blends like an image layer:
// mix (screen, Blend (screen, text), alpha). The fragment returns Blend (backdrop, text) and GL's
// src-alpha blend does the mix, so coverage edges and alpha behave as in normal mode
const char* kBlendPrelude = R"glsl(
#define CAST3(x) vec3(x)
#define saturate(x) clamp(x, 0.0, 1.0)
)glsl";
const char* kBlendTail = R"glsl(
uniform sampler2D uBackdrop;
uniform vec4 uViewport;
vec3 blendedText (vec3 text) {
    vec3 screen = texture(uBackdrop, (gl_FragCoord.xy - uViewport.xy) / uViewport.zw).rgb;
    return ApplyBlending(BLENDMODE, screen, text, 1.0);
}
#define BLENDED(c) blendedText(c)
)glsl";

GLuint compileShader (GLenum type, const char* source) {
    GLuint shader = glCreateShader (type);
    glShaderSource (shader, 1, &source, nullptr);
    glCompileShader (shader);

    GLint status = GL_FALSE;
    glGetShaderiv (shader, GL_COMPILE_STATUS, &status);
    if (status != GL_TRUE) {
	char log[1024];
	glGetShaderInfoLog (shader, sizeof (log), nullptr, log);
	sLog.error ("CText shader compile failed: ", log);
	glDeleteShader (shader);
	return 0;
    }
    return shader;
}
} // namespace

CText::CText (Wallpapers::CScene& scene, const Text& text) :
    CObject (scene, text), ScriptableObject (scene, text), m_text (text) {
    this->registerProperty ("color", *text.color->value);
    this->registerProperty ("alpha", *text.alpha->value);
    this->registerProperty ("origin", *text.origin->value);
    this->registerProperty ("scale", *text.scale->value);
    this->registerProperty ("visible", *text.visible->value);
    this->registerProperty ("pointSize", *text.pointSize->value);
    this->registerProperty ("text", *text.text->value);
    this->registerProperty ("size", this->m_scriptSize);
    this->registerProperty ("blur", *text.blur->value);
    this->registerProperty ("blursize", *text.blurSize->value);
    this->registerProperty ("dropshadow", *text.dropShadow->value);
    this->registerProperty ("dropshadowcolor", *text.dropShadowColor->value);
    this->registerProperty ("dropshadowoffset", *text.dropShadowOffset->value);
    this->registerProperty ("dropshadowopacity", *text.dropShadowOpacity->value);
    this->registerProperty ("dropshadowsize", *text.dropShadowSize->value);
    this->registerProperty ("pointSize", *text.pointSize->value);

    // scripts on the effects, as CImage registers its own (3589454154 fades its clock in with opacity's alpha)
    if (text.effectLayer != nullptr) {
	const auto& effects = text.effectLayer->effects;
	for (std::size_t e = 0; e < effects.size (); e++) {
	    const std::string prefix = "effects[" + std::to_string (e) + "].";
	    if (effects[e]->visible->value->getScriptSource ().has_value ()) {
		this->registerProperty (prefix + "visible", *effects[e]->visible->value);
	    }
	    const auto& overrides = effects[e]->passOverrides;
	    for (std::size_t p = 0; p < overrides.size (); p++) {
		for (const auto& [name, setting] : overrides[p]->constants) {
		    if (setting != nullptr && setting->value->getScriptSource ().has_value ()) {
			this->registerProperty (
			    prefix + "passes[" + std::to_string (p) + "]." + name, *setting->value
			);
		    }
		}
	    }
	}
    }
}

CText::~CText () {
    if (m_layerHandle != Scripting::kInvalidLayerHandle) {
	this->getScene ().getScriptEngine ().destroyLayer (m_layerHandle);
	m_layerHandle = Scripting::kInvalidLayerHandle;
    }
    if (m_vbo != 0) {
	glDeleteBuffers (1, &m_vbo);
    }
    if (m_vao != 0) {
	glDeleteVertexArrays (1, &m_vao);
    }
    if (m_program != 0) {
	glDeleteProgram (m_program);
    }
    if (m_texture != 0) {
	glDeleteTextures (1, &m_texture);
    }
    if (m_backdrop != 0) {
	glDeleteTextures (1, &m_backdrop);
    }
    if (m_ftFace != nullptr) {
	FT_Done_Face (m_ftFace);
    }
    if (m_fallbackFace != nullptr) {
	FT_Done_Face (m_fallbackFace);
    }
    if (m_ftLibrary != nullptr) {
	FT_Done_FreeType (m_ftLibrary);
    }
}

void CText::setup () {
    const bool scripted = m_text.text->value->getScriptSource ().has_value ();
    const auto& text = m_text.text->value->getString ();

    // Nothing to render and no script to produce text later → bail.
    if (text.empty () && !scripted) {
	return;
    }

    if (!initFreeType ()) {
	return;
    }

    m_fontPath = m_text.font;
    if (!loadEmbeddedFont (m_text.font) && !loadSystemFont ()) {
	return;
    }

    loadEffects ();

    m_lastPixelSize = computeEffectivePixelSize ();
    FT_Set_Pixel_Sizes (m_ftFace, 0, static_cast<FT_UInt> (m_lastPixelSize));

    // with effect passes the layer's own last pass does the blending
    buildShader (m_effectPasses ? 0 : m_text.colorBlendMode->value->getInt ());
    // Scripted text may have an empty placeholder; use a single space so the
    // glyph texture has non-zero dimensions until the script produces a value.
    rebuildTextureFrom (text.empty () ? std::string (" ") : text);


    m_valid = m_texture != 0 && m_program != 0 && m_vao != 0;

    if (m_valid && m_effectPasses) {
	const glm::ivec2 size = layerBufferSize ();
	m_layerSource = this->getScene ().create (
	    "_rt_textLayer_" + std::to_string (this->getId ()), TextureFormat_ARGB8888, TextureFlags_ClampUVs, 1.0f,
	    size, size
	);
	m_effectLayer = std::make_unique<CImage> (this->getScene (), *m_text.effectLayer);
	m_effectLayer->setup ();
    }
}

bool CText::initFreeType () {
    if (FT_Init_FreeType (&m_ftLibrary) == 0) {
	return true;
    }
    sLog.error ("CText: FT_Init_FreeType failed for object ", m_text.name);
    return false;
}

bool CText::loadEmbeddedFont (const std::string& path) {
    // Wallpapers packed in .pkg don't expose physical paths, so we read the font
    // into memory and use FT_New_Memory_Face. m_fontData must outlive the face.
    // `systemfont_*` references signal "use a system font"; let the fallback handle them.
    if (path.empty () || path.rfind ("systemfont_", 0) == 0) {
	return false;
    }

    try {
	auto stream = getAssetLocator ().read (path);
	stream->seekg (0, std::ios::end);
	const auto size = stream->tellg ();
	stream->seekg (0, std::ios::beg);
	m_fontData.resize (static_cast<size_t> (size));
	stream->read (reinterpret_cast<char*> (m_fontData.data ()), size);

	if (FT_New_Memory_Face (
		m_ftLibrary, m_fontData.data (), static_cast<FT_Long> (m_fontData.size ()), 0, &m_ftFace
	    )
	    == 0) {
	    return true;
	}

	sLog.error ("CText: FT_New_Memory_Face failed for '", path, "', falling back to system font");
    } catch (const std::exception& e) {
	sLog.error ("CText: cannot read font '", path, "': ", e.what (), ", falling back to system font");
    }

    m_fontData.clear ();
    return false;
}

void CText::switchFont (const std::string& path) {
    m_fontPath = path;
    FT_Face oldFace = m_ftFace;
    std::vector<uint8_t> oldData;
    oldData.swap (m_fontData);
    m_ftFace = nullptr;
    if (!loadEmbeddedFont (path)) {
	m_ftFace = oldFace;
	m_fontData.swap (oldData);
	return;
    }
    if (oldFace != nullptr) {
	FT_Done_Face (oldFace);
    }
    FT_Set_Pixel_Sizes (m_ftFace, 0, static_cast<FT_UInt> (m_lastPixelSize));
    m_lastRenderedText.clear (); // forces the rebuild below
}

bool CText::loadSystemFont () {
    std::string fontPath;
    for (const auto& candidate : kFontCandidates) {
	if (std::filesystem::exists (candidate)) {
	    fontPath = candidate;
	    break;
	}
    }
    if (fontPath.empty ()) {
	sLog.error ("CText: no usable system font found");
	return false;
    }
    if (FT_New_Face (m_ftLibrary, fontPath.c_str (), 0, &m_ftFace) != 0) {
	sLog.error ("CText: FT_New_Face failed for ", fontPath);
	return false;
    }
    return true;
}

unsigned int CText::computeEffectivePixelSize () const {
    // WE rasterizes text at 300 dpi: its text buffer is pointsize * 300/72 texels per em, and the
    // object's scale chain sizes that buffer on screen. Measured against WE on 3326873240 (2026-10-29):
    // six texts with scale chains 0.11-0.52 all land at pointsize * 4.13 * chain. This used to cancel
    // the scale instead (raster at pointsize / scale), so every text came out pointsize pixels tall:
    // the date 2.2x too big, the weekday half size. Blur offsets are in these texels too
    constexpr float kTextDpi = 300.0f / 72.0f;
    return std::max<unsigned int> (1u, static_cast<unsigned int> (std::lround (m_text.pointSize->value->getFloat () * kTextDpi)));
}

void CText::initScriptLayer () {
    const auto& script = m_text.text->value->getScriptSource ();

    if (!script.has_value ()) {
	return;
    }

    m_layerHandle = this->getScene ().getScriptEngine ().createLayerScript (
	*script, m_text.text->value->getProperties (), m_text.text->value->getString ()
    );

    if (m_layerHandle == Scripting::kInvalidLayerHandle) {
	sLog.error ("CText: createLayerScript failed for '", m_text.name, "'");
    }
}

namespace {
// UTF-8 to code points; a malformed byte stands for itself (Latin-1), as before
std::vector<char32_t> decodeUtf8 (const std::string& text) {
    std::vector<char32_t> out;
    out.reserve (text.size ());

    for (size_t i = 0; i < text.size ();) {
	const auto c = static_cast<unsigned char> (text[i]);
	const int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
	char32_t cp = extra == 3 ? c & 0x07 : extra == 2 ? c & 0x0F : extra == 1 ? c & 0x1F : c;
	bool ok = i + extra < text.size () + (extra == 0 ? 1 : 0);

	for (int k = 1; ok && k <= extra; k++) {
	    const auto next = static_cast<unsigned char> (text[i + k]);
	    ok = (next & 0xC0) == 0x80;
	    cp = (cp << 6) | (next & 0x3F);
	}

	out.push_back (ok ? cp : static_cast<char32_t> (c));
	i += ok ? extra + 1 : 1;
    }

    return out;
}

// For characters the scene's font lacks (3326873240's custom text is Chinese in a Latin font). Windows
// falls back to Microsoft YaHei; Noto Sans CJK SC is the nearest thing here
const char* kFallbackFonts[] = {
    "/usr/share/fonts/google-noto-sans-cjk-vf-fonts/NotoSansCJK-VF.ttc",
    "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf",
};
} // namespace

FT_Face CText::faceFor (char32_t cp) {
    if (FT_Get_Char_Index (m_ftFace, cp) != 0 || cp < 0x80) {
	return m_ftFace;
    }

    if (!m_fallbackTried) {
	m_fallbackTried = true;

	for (const auto* path : kFallbackFonts) {
	    if (!std::filesystem::exists (path)) {
		continue;
	    }

	    // a collection: take its Simplified Chinese face, else the first
	    FT_Face first = nullptr;
	    if (FT_New_Face (m_ftLibrary, path, 0, &first) != 0) {
		continue;
	    }

	    const FT_Long faces = first->num_faces;
	    m_fallbackFace = first;

	    for (FT_Long index = 1; index < faces; index++) {
		FT_Face face = nullptr;
		if (FT_New_Face (m_ftLibrary, path, index, &face) != 0) {
		    continue;
		}
		const std::string family = face->family_name ? face->family_name : "";
		if (family.find (" SC") != std::string::npos) {
		    FT_Done_Face (m_fallbackFace);
		    m_fallbackFace = face;
		    break;
		}
		FT_Done_Face (face);
	    }
	    break;
	}
    }

    if (m_fallbackFace == nullptr || FT_Get_Char_Index (m_fallbackFace, cp) == 0) {
	return m_ftFace;
    }

    FT_Set_Pixel_Sizes (m_fallbackFace, 0, static_cast<FT_UInt> (m_lastPixelSize));
    return m_fallbackFace;
}

void CText::rebuildTextureFrom (const std::string& text) {
    // Two-pass rasterization: first measure each line's box, then rasterize every glyph into a single
    // grayscale bitmap. Lines ("\n") stack one font line-height apart and are aligned left, centre or right
    // (horizontalalign) within the widest.
    //
    // Safe to call repeatedly: GL handles (texture, VAO, VBO) are reused when
    // already allocated, so dynamic/scripted text can regenerate the glyph
    // bitmap every time the rendered string changes without leaking.
    std::vector<std::vector<char32_t>> lines (1);

    for (const char32_t cp : decodeUtf8 (text)) {
	if (cp == U'\n') {
	    lines.emplace_back ();
	} else if (cp != U'\r') {
	    lines.back ().push_back (cp);
	}
    }

    struct LineBox {
	int width = 0;
	int ascent = 0;
	int descent = 0;
    };
    std::vector<LineBox> boxes (lines.size ());

    for (size_t l = 0; l < lines.size (); l++) {
	for (const char32_t cp : lines[l]) {
	    FT_Face face = this->faceFor (cp);
	    if (FT_Load_Char (face, cp, FT_LOAD_RENDER) != 0) {
		continue;
	    }
	    boxes[l].width += face->glyph->advance.x >> 6;
	    boxes[l].ascent = std::max (boxes[l].ascent, face->glyph->bitmap_top);
	    boxes[l].descent
		= std::max (boxes[l].descent, static_cast<int> (face->glyph->bitmap.rows) - face->glyph->bitmap_top);
	}
    }

    // one line keeps its tight box; more stack a font line-height apart
    const int lineHeight = std::max (1, static_cast<int> (m_ftFace->size->metrics.height >> 6));
    int maxWidth = 1;
    for (const auto& box : boxes) {
	maxWidth = std::max (maxWidth, box.width);
    }
    const int glyphWidth = maxWidth;
    int height = std::max (
	1, lines.size () == 1 ? boxes[0].ascent + boxes[0].descent
			      : boxes.front ().ascent + lineHeight * static_cast<int> (lines.size () - 1)
		+ boxes.back ().descent
    );
    std::vector<uint8_t> pixels (static_cast<size_t> (glyphWidth) * height, 0);

    int baseline = boxes.front ().ascent;
    for (size_t l = 0; l < lines.size (); l++, baseline += lineHeight) {
	int penX = m_text.alignment == "left" ? 0
	    : m_text.alignment == "right"     ? glyphWidth - boxes[l].width
					      : (glyphWidth - boxes[l].width) / 2;

	for (const char32_t cp : lines[l]) {
	    FT_Face face = this->faceFor (cp);
	    if (FT_Load_Char (face, cp, FT_LOAD_RENDER) != 0) {
		continue;
	    }

	    const auto& bmp = face->glyph->bitmap;
	    const int originX = penX + face->glyph->bitmap_left;
	    const int originY = baseline - face->glyph->bitmap_top;

	    for (unsigned int row = 0; row < bmp.rows; ++row) {
		for (unsigned int col = 0; col < bmp.width; ++col) {
		    const int dstX = originX + static_cast<int> (col);
		    const int dstY = originY + static_cast<int> (row);
		    if (dstX < 0 || dstX >= glyphWidth || dstY < 0 || dstY >= height) {
			continue;
		    }
		    auto& dst = pixels[static_cast<size_t> (dstY) * glyphWidth + dstX];
		    dst = std::max (dst, bmp.buffer[row * bmp.pitch + col]);
		}
	    }

	    penX += face->glyph->advance.x >> 6;
	}
    }

    int width = glyphWidth;
    m_inkWidth = static_cast<float> (glyphWidth);
    // Match WE's vertical text anchoring (wallpaper64.exe FUN_140256f20 + FUN_140258050):
    // WE positions line 0's baseline from the primary face's metrics (ascender, descender,
    // height) rather than the string's tight glyph box, so strings without descenders or
    // tall glyphs keep the font's baseline. blurCoverage/applyTextStyle pad symmetrically.
    const float fontAscender = static_cast<float> (m_ftFace->size->metrics.ascender >> 6);
    const float fontDescender = static_cast<float> (m_ftFace->size->metrics.descender >> 6);
    const float lineStep = static_cast<float> (lineHeight);
    const float trailingLines = static_cast<float> (lines.size () - 1);
    float weBaselineY = (fontAscender - trailingLines * lineStep) * 0.5f;
    if (m_text.verticalalign == "top") {
	weBaselineY = fontAscender;
    } else if (m_text.verticalalign == "bottom") {
	weBaselineY = fontDescender - trailingLines * lineStep;
    }
    const float ctextBaselineY = static_cast<float> (boxes.front ().ascent) - static_cast<float> (height) * 0.5f;
    m_verticalOffset = weBaselineY - ctextBaselineY;
    m_weBufferHeight = (fontAscender - fontDescender) + trailingLines * lineStep;
    m_bufferOffset = weBaselineY - (fontAscender - trailingLines * lineStep) * 0.5f;
    perspectiveCoverage (pixels, width, height);
    blurCoverage (pixels, width, height);

    const bool useBlur = m_text.blur->value->getBool ();
    const bool useShadow = m_text.dropShadow->value->getBool ();
    m_lastBlur = useBlur;
    m_lastBlurSize = m_text.blurSize->value->getFloat ();
    m_lastDropShadow = useShadow;
    m_lastDropShadowSize = m_text.dropShadowSize->value->getFloat ();
    m_lastDropShadowOffset = m_text.dropShadowOffset->value->getVec2 ();

    std::vector<uint8_t> shadowPixels;
    if (useBlur || useShadow) {
	applyTextStyle (pixels, width, height, shadowPixels);
    }

    const bool firstUpload = (m_texture == 0);
    if (firstUpload) {
	glGenTextures (1, &m_texture);
    }
    glBindTexture (GL_TEXTURE_2D, m_texture);
    glPixelStorei (GL_UNPACK_ALIGNMENT, 1);
    if (useShadow) {
	std::vector<uint8_t> rgPixels (pixels.size () * 2);
	for (size_t i = 0; i < pixels.size (); i++) {
	    rgPixels[2 * i] = pixels[i];
	    rgPixels[2 * i + 1] = shadowPixels[i];
	}
	glTexImage2D (GL_TEXTURE_2D, 0, GL_RG8, width, height, 0, GL_RG, GL_UNSIGNED_BYTE, rgPixels.data ());
    } else {
	glTexImage2D (GL_TEXTURE_2D, 0, GL_RED, width, height, 0, GL_RED, GL_UNSIGNED_BYTE, pixels.data ());
    }
    // the raster is several times the size it is drawn at (computeEffectivePixelSize), and an audio
    // scale script now changes that size every frame: without mipmaps the minified glyphs shimmer
    glGenerateMipmap (GL_TEXTURE_2D);
    if (firstUpload) {
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    m_textureSize = { width, height };
    m_quadSize = { static_cast<float> (width), static_cast<float> (height) };
    // scripts' "size": the rendered text block, before scale (they fit backgrounds to it)
    m_scriptSize.update (m_quadSize, DynamicValue::UpdateSource::Initialization);
    m_lastRenderedText = text;

    uploadQuadVertices ();
}

void CText::buildShader (int blendMode) {
    // remembered even when it falls back to normal, so render () doesn't retry every frame
    m_programBlendMode = blendMode;
    m_blendActive = false;
    if (blendMode != 0) {
	std::string blending;
	try {
	    blending = this->getAssetLocator ().includeShader ("common_blending.h");
	} catch (std::exception&) {
	}
	if (!blending.empty ()
	    && buildProgram (
		"#version 330 core\n#define BLENDMODE " + std::to_string (blendMode) + "\n" + kBlendPrelude + blending
		+ kBlendTail + kFragmentShader
	    )) {
	    m_blendActive = true;
	    return;
	}
	sLog.error ("CText '", m_text.name, "': colorBlendMode ", blendMode, " not available, drawn as normal");
    }
    buildProgram (std::string ("#version 330 core\n#define BLENDED(c) (c)\n") + kFragmentShader);
}

bool CText::buildProgram (const std::string& fragment) {
    GLuint vs = compileShader (GL_VERTEX_SHADER, kVertexShader);
    GLuint fs = compileShader (GL_FRAGMENT_SHADER, fragment.c_str ());
    if (vs == 0 || fs == 0) {
	if (vs) {
	    glDeleteShader (vs);
	}
	if (fs) {
	    glDeleteShader (fs);
	}
	return false;
    }

    m_program = glCreateProgram ();
    glAttachShader (m_program, vs);
    glAttachShader (m_program, fs);
    glLinkProgram (m_program);
    glDeleteShader (vs);
    glDeleteShader (fs);

    GLint status = GL_FALSE;
    glGetProgramiv (m_program, GL_LINK_STATUS, &status);
    if (status != GL_TRUE) {
	char log[1024];
	glGetProgramInfoLog (m_program, sizeof (log), nullptr, log);
	sLog.error ("CText program link failed: ", log);
	glDeleteProgram (m_program);
	m_program = 0;
	return false;
    }

    m_uMVP = glGetUniformLocation (m_program, "uMVP");
    m_uColor = glGetUniformLocation (m_program, "uColor");
    m_uShadowColor = glGetUniformLocation (m_program, "uShadowColor");
    m_uTexture = glGetUniformLocation (m_program, "uTexture");
    m_uBackdrop = glGetUniformLocation (m_program, "uBackdrop");
    m_uViewport = glGetUniformLocation (m_program, "uViewport");
    return true;
}

void CText::snapshotBackdrop () {
    GLint viewport[4] = { 0, 0, 0, 0 };
    glGetIntegerv (GL_VIEWPORT, viewport);
    GLint drawFbo = 0;
    glGetIntegerv (GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
    GLint readFbo = 0;
    glGetIntegerv (GL_READ_FRAMEBUFFER_BINDING, &readFbo);
    glBindFramebuffer (GL_READ_FRAMEBUFFER, drawFbo);

    glActiveTexture (GL_TEXTURE1);
    if (m_backdrop == 0) {
	glGenTextures (1, &m_backdrop);
	glBindTexture (GL_TEXTURE_2D, m_backdrop);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    } else {
	glBindTexture (GL_TEXTURE_2D, m_backdrop);
    }
    if (m_backdropSize != glm::ivec2 (viewport[2], viewport[3])) {
	m_backdropSize = { viewport[2], viewport[3] };
	glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, viewport[2], viewport[3], 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    glCopyTexSubImage2D (GL_TEXTURE_2D, 0, 0, 0, viewport[0], viewport[1], viewport[2], viewport[3]);
    glBindFramebuffer (GL_READ_FRAMEBUFFER, readFbo);

    glUniform1i (m_uBackdrop, 1);
    glUniform4f (
	m_uViewport, static_cast<float> (viewport[0]), static_cast<float> (viewport[1]),
	static_cast<float> (viewport[2]), static_cast<float> (viewport[3])
    );
}

void CText::uploadQuadVertices () {
    // Quad centered at the origin, sized in pixels. Scene-space placement is
    // done via the model matrix using the object's origin/scale. VBO contents
    // are re-uploaded whenever the glyph bitmap is rebuilt so the quad always
    // matches the current texture dimensions.
    const float hx = m_quadSize.x * 0.5f;
    const float hy = m_quadSize.y * 0.5f;
    // With vflip=true (Wayland/GLFW), GL y- = screen top. So the quad bottom (y=-hy,
    // lower GL y) appears at screen top. UV.v=0 here = FT glyph top → shows at screen top ✓
    const float verts[] = {
	// pos        // uv
	-hx, -hy, 0.0f, 0.0f, hx, -hy, 1.0f, 0.0f, hx,  hy, 1.0f, 1.0f,
	-hx, -hy, 0.0f, 0.0f, hx, hy,  1.0f, 1.0f, -hx, hy, 0.0f, 1.0f,
    };

    const bool firstUpload = (m_vao == 0);
    if (firstUpload) {
	glGenVertexArrays (1, &m_vao);
	glGenBuffers (1, &m_vbo);
    }
    glBindVertexArray (m_vao);
    glBindBuffer (GL_ARRAY_BUFFER, m_vbo);
    glBufferData (GL_ARRAY_BUFFER, sizeof (verts), verts, GL_DYNAMIC_DRAW);
    if (firstUpload) {
	glEnableVertexAttribArray (0);
	glVertexAttribPointer (0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof (float), reinterpret_cast<void*> (0));
	glEnableVertexAttribArray (1);
	glVertexAttribPointer (
	    1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof (float), reinterpret_cast<void*> (2 * sizeof (float))
	);
    }
    glBindVertexArray (0);
}

void CText::render () {
    if (!m_valid) {
	return;
    }
    // groupVisible is the copy a visibility script drives (see CObject::localTransform)
    if (!m_text.visible->value->getBool () || !m_text.groupVisible->value->getBool ()) {
	return;
    }

#if !NDEBUG
    std::string str = "Text " + this->getObject ().name + " (" + std::to_string (this->getObject ().id) + ")";
    glPushDebugGroup (GL_DEBUG_SOURCE_APPLICATION, 0, -1, str.c_str ());
#endif /* DEBUG */
    // the text is whatever the `text` property holds now: its own script runs on the property-script path
    // (ScriptEngine::queueScript, full thisLayer/thisScene API) and other layers' scripts write it through
    // `thisScene.getLayer (name).text`. A separate text-only sandbox with no getLayer/getEffect threw every frame
    // in 3122339805, so its clocks read 00:00:00 and its pop-up windows never opened
    std::string renderedText = m_text.text->value->getString ();
    if (renderedText.empty ()) {
	renderedText = " ";
    }
    if (m_text.text->value->getScriptSource ().has_value ()) {
	if (const std::string font = this->getScene ().getScriptEngine ().objectFont (*this);
	    !font.empty () && font != m_fontPath) {
	    switchFont (font);
	}
    }

    const unsigned int pixelSize = computeEffectivePixelSize ();
    const bool styleDirty = m_lastBlur != m_text.blur->value->getBool ()
	|| (m_lastBlur && m_lastBlurSize != m_text.blurSize->value->getFloat ())
	|| m_lastDropShadow != m_text.dropShadow->value->getBool ()
	|| (m_lastDropShadow
	    && (m_lastDropShadowSize != m_text.dropShadowSize->value->getFloat ()
		|| m_lastDropShadowOffset != m_text.dropShadowOffset->value->getVec2 ()));
    if (pixelSize != m_lastPixelSize) {
	m_lastPixelSize = pixelSize;
	FT_Set_Pixel_Sizes (m_ftFace, 0, static_cast<FT_UInt> (m_lastPixelSize));
	rebuildTextureFrom (renderedText);
    } else if (renderedText != m_lastRenderedText || styleDirty) {
	rebuildTextureFrom (renderedText);
    }

    const glm::vec4 color = pulsed (m_text.color->value->getVec4 ());
    const float alpha = m_text.alpha->value->getFloat ();
    // text inside a group (clock widgets) takes the group's origin and scale
    const auto transform = this->resolveTransform (m_text);
    const glm::vec3 scale = transform.scale;
    const glm::vec3 origin = transform.origin;

    // Scene coordinates are y-up from the bottom-left, as for images (CImage maps scene_h - y, which phase 2
    // matched to WE pixel for pixel). This used to map y as y-down, so a text sat mirrored about the middle
    // of the screen: 3326873240's clock widget came out at the bottom with its seconds under the clock
    // instead of above it. The quad itself stays as it is (glyphs upright), only its position flips
    const float scene_w = getScene ().getCamera ().getWidth ();
    const float scene_h = getScene ().getCamera ().getHeight ();
    // Flat text draws on the canvas z = 0 plane like CImage; passing origin.z (e.g. 50 on 3151551777's
    // date widget) pushes the quad in front of the near plane and clips it out
    const glm::vec3 gl_origin = {
	origin.x - scene_w * 0.5f,
	scene_h * 0.5f - origin.y,
	0.0f,
    };

    glm::mat4 model = glm::translate (glm::mat4 (1.0f), gl_origin);
    if (transform.angle != 0.0f) {
	// CText's quad uses vflip=+y down on screen, so +angle tilts CCW on screen to match WE's angles.z
	model = glm::rotate (model, transform.angle, glm::vec3 (0.0f, 0.0f, 1.0f));
    }
    model = glm::scale (model, scale);
    if (getScene ().getScene ().camera.projection.isPerspective) {
	model = this->worldMatrixYDown (m_text);
	glDisable (GL_DEPTH_TEST);
	glDisable (GL_CULL_FACE);
    }
    // horizontalalign also anchors the text at its origin: left = the text starts there, right = it
    // ends there (centre = centred, as before). 3804906814's clock/date/day sit at x=60 left-aligned and
    // came out centred on x=60, half off the screen. Shifted by the ink width, not the blur padding.
    const float shiftX = (m_text.alignment == "left" || m_text.alignment == "right")
	? m_inkWidth * 0.5f * (m_text.alignment == "left" ? 1.0f : -1.0f)
	: 0.0f;
    if (shiftX != 0.0f || m_verticalOffset != 0.0f) {
	model = glm::translate (model, glm::vec3 (shiftX, m_verticalOffset, 0.0f));
    }

    const glm::mat4 mvp = getScene ().getCamera ().getProjection () * getScene ().getCamera ().getLookAt () * model;

    glEnable (GL_BLEND);
    // a transparent overlay keeps premultiplied coverage (CPass::setupRenderFramebuffer)
    if (this->getContext ().getApp ().getContext ().settings.render.transparent) {
	glBlendFuncSeparate (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    } else {
	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }

    const glm::vec4 shadowColor = m_text.dropShadow->value->getBool ()
	? glm::vec4 (m_text.dropShadowColor->value->getVec3 (), m_text.dropShadowOpacity->value->getFloat ())
	: glm::vec4 (0.0f);

    if (m_effectLayer != nullptr) {
	renderThroughEffects (glm::vec4 (glm::vec3 (color), color.a * alpha), shadowColor, shiftX);
#if !NDEBUG
	glPopDebugGroup ();
#endif /* DEBUG */
	return;
    }

    if (const int blendMode = m_text.colorBlendMode->value->getInt (); blendMode != m_programBlendMode) {
	glDeleteProgram (m_program);
	m_program = 0;
	buildShader (blendMode);
    }
    glUseProgram (m_program);
    if (m_blendActive) {
	snapshotBackdrop ();
    }
    glUniformMatrix4fv (m_uMVP, 1, GL_FALSE, glm::value_ptr (mvp));
    glUniform4f (m_uColor, color.r, color.g, color.b, color.a * alpha);
    glUniform4f (m_uShadowColor, shadowColor.r, shadowColor.g, shadowColor.b, shadowColor.a);

    glActiveTexture (GL_TEXTURE0);
    glBindTexture (GL_TEXTURE_2D, m_texture);
    glUniform1i (m_uTexture, 0);

    glBindVertexArray (m_vao);
    glDrawArrays (GL_TRIANGLES, 0, 6);
    glBindVertexArray (0);
#if !NDEBUG
    glPopDebugGroup ();
#endif /* DEBUG */
}

namespace {
// a material pass's combo, the effect's override winning
int comboOf (const MaterialPass& pass, const ImageEffectPassOverride* override, const char* name, int fallback) {
    if (override != nullptr) {
	if (const auto it = override->combos.find (name); it != override->combos.end ()) {
	    return it->second;
	}
    }
    const auto it = pass.combos.find (name);
    return it != pass.combos.end () ? it->second : fallback;
}

const DynamicValue* constantOf (const ImageEffectPassOverride* override, const char* name) {
    if (override == nullptr) {
	return nullptr;
    }
    const auto it = override->constants.find (name);
    return it != override->constants.end () && it->second ? it->second->value.get () : nullptr;
}

float floatOf (const ImageEffectPassOverride* override, const char* name, float fallback) {
    const auto* value = constantOf (override, name);
    return value != nullptr ? value->getFloat () : fallback;
}

glm::vec2 vec2Of (const ImageEffectPassOverride* override, const char* name, glm::vec2 fallback) {
    const auto* value = constantOf (override, name);
    return value != nullptr ? value->getVec2 () : fallback;
}

glm::vec3 vec3Of (const ImageEffectPassOverride* override, const char* name, glm::vec3 fallback) {
    const auto* value = constantOf (override, name);
    return value != nullptr ? value->getVec3 () : fallback;
}

float smoothstep (float edge0, float edge1, float x) {
    const float t = std::clamp ((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
} // namespace

bool CText::needsPasses (const ImageEffect& effect) {
    const bool scriptedVisible = effect.visible->value->getScriptSource ().has_value ();
    if ((!effect.visible->value->getBool () && !scriptedVisible) || effect.effect == nullptr) {
	return false;
    }
    if (scriptedVisible) {
	return true;
    }
    for (const auto& override : effect.passOverrides) {
	for (const auto& [name, setting] : override->constants) {
	    if (setting != nullptr && setting->value->getScriptSource ().has_value ()) {
		return true;
	    }
	}
    }

    std::vector<const MaterialPass*> passes;
    for (const auto& pass : effect.effect->passes) {
	if (pass->material.has_value ()) {
	    for (const auto& materialPass : (*pass->material)->passes) {
		passes.push_back (materialPass.get ());
	    }
	}
    }
    if (passes.empty ()) {
	return false;
    }

    const std::string& shader = passes.front ()->shader;
    const auto* o = effect.passOverrides.empty () ? nullptr : effect.passOverrides.front ().get ();
    if (shader.find ("blur_precise_gaussian") != std::string::npos) {
	return passes.size () != 2;
    }
    if (shader == "effects/perspective") {
	// vertex mode, or the older perspective.vert (3151551777's assets) with corner points, not edge insets
	return passes.size () != 1 || comboOf (*passes.front (), o, "MODE", 0) != 0 || constantOf (o, "point0")
	    || constantOf (o, "point1") || constantOf (o, "point2") || constantOf (o, "point3");
    }
    return shader != "effects/pulse";
}

glm::ivec2 CText::layerBufferSize () const {
    GLint limit = 8192;
    glGetIntegerv (GL_MAX_TEXTURE_SIZE, &limit);
    const glm::ivec2 size (glm::round (glm::vec2 (m_inkWidth, m_weBufferHeight) + 2.0f * m_text.padding));
    return glm::clamp (size, glm::ivec2 (1), glm::ivec2 (limit));
}

void CText::renderThroughEffects (const glm::vec4& color, const glm::vec4& shadowColor, const float shiftX) {
    const glm::ivec2 size = layerBufferSize ();
    if (size != glm::ivec2 (m_layerSource->getRealWidth (), m_layerSource->getRealHeight ())) {
	m_layerSource->resize (size.x, size.y);
	m_effectLayer->resizeLayer (size);
    }

    const auto& layer = *m_text.effectLayer;
    constexpr auto source = DynamicValue::UpdateSource::Initialization;
    layer.origin->value->update (m_text.origin->value->getVec3 (), source);
    layer.scale->value->update (m_text.groupScale->value->getVec3 (), source);
    layer.angles->value->update (m_text.groupAngles->value->getVec3 (), source);
    m_effectLayer->setLayerOffset ({ shiftX, -m_bufferOffset });

    // the glyph quad into the buffer, texel on texel (the coverage can be odd where the buffer is even)
    const glm::vec2 half = glm::vec2 (size) * 0.5f;
    const glm::vec2 corner = glm::round (half + glm::vec2 (0.0f, m_verticalOffset - m_bufferOffset) - m_quadSize * 0.5f);
    const glm::vec2 centre = corner + m_quadSize * 0.5f - half;
    const glm::mat4 mvp = glm::translate (
	glm::scale (glm::mat4 (1.0f), glm::vec3 (1.0f / half.x, 1.0f / half.y, 1.0f)), glm::vec3 (centre, 0.0f)
    );

    glBindFramebuffer (GL_FRAMEBUFFER, m_layerSource->getFramebuffer ());
    glViewport (0, 0, size.x, size.y);
    glColorMask (true, true, true, true);
    GLfloat previousClearColor[4] = {};
    glGetFloatv (GL_COLOR_CLEAR_VALUE, previousClearColor);
    // the text's colour with no alpha around the glyphs, so an effect that filters rgb finds no dark rim
    glClearColor (color.r, color.g, color.b, 0.0f);
    glClear (GL_COLOR_BUFFER_BIT);
    glClearColor (previousClearColor[0], previousClearColor[1], previousClearColor[2], previousClearColor[3]);
    glDisable (GL_BLEND);
    glDisable (GL_DEPTH_TEST);
    glDisable (GL_CULL_FACE);

    glUseProgram (m_program);
    glUniformMatrix4fv (m_uMVP, 1, GL_FALSE, glm::value_ptr (mvp));
    glUniform4f (m_uColor, color.r, color.g, color.b, color.a);
    glUniform4f (m_uShadowColor, shadowColor.r, shadowColor.g, shadowColor.b, shadowColor.a);
    glActiveTexture (GL_TEXTURE0);
    glBindTexture (GL_TEXTURE_2D, m_texture);
    glUniform1i (m_uTexture, 0);
    glBindVertexArray (m_vao);
    glDrawArrays (GL_TRIANGLES, 0, 6);
    glBindVertexArray (0);

    m_effectLayer->render ();
}

void CText::loadEffects () {
    if (m_text.effectLayer == nullptr) {
	return;
    }
    const auto& effects = m_text.effectLayer->effects;
    m_effectPasses = std::ranges::any_of (effects, [] (const auto& effect) { return needsPasses (*effect); });
    if (m_effectPasses) {
	return;
    }

    for (const auto& effect : effects) {
	if (!effect->visible->value->getBool () || !effect->effect) {
	    continue;
	}

	// the material passes of the effect, each with the scene's override for it (in order)
	std::vector<std::pair<const MaterialPass*, const ImageEffectPassOverride*>> passes;
	size_t index = 0;
	for (const auto& pass : effect->effect->passes) {
	    if (!pass->material.has_value ()) {
		continue;
	    }
	    for (const auto& materialPass : (*pass->material)->passes) {
		const auto* override = index < effect->passOverrides.size () ? effect->passOverrides[index].get () : nullptr;
		passes.emplace_back (materialPass.get (), override);
		index++;
	    }
	}

	if (passes.empty ()) {
	    continue;
	}

	const std::string& shader = passes.front ().first->shader;

	if (shader.find ("blur_precise_gaussian") != std::string::npos && passes.size () == 2) {
	    // blur_precise: horizontal into a buffer, then vertical; g_Scale is in texels of the text's buffer
	    const auto& [x, xOverride] = passes[0];
	    const auto& [y, yOverride] = passes[1];
	    m_blurs.push_back (Blur {
		.kernel = comboOf (*x, xOverride, "KERNEL", 0),
		.scale = { vec2Of (xOverride, "scale", glm::vec2 (1.0f)).x, vec2Of (yOverride, "scale", glm::vec2 (1.0f)).y },
		.alpha = comboOf (*y, yOverride, "BLURALPHA", 1) != 0,
	    });
	} else if (shader == "effects/perspective" && passes.size () == 1) {
	    const auto& [pass, o] = passes.front ();
	    if (!m_blurs.empty ()) {
		sLog.out ("CText '", m_text.name, "': perspective after a blur is drawn before it");
	    }
	    m_perspectives.push_back (Perspective {
		.top = floatOf (o, "top", 0.0f),
		.bottom = floatOf (o, "bottom", 0.0f),
		.left = floatOf (o, "left", 0.0f),
		.right = floatOf (o, "right", 0.0f),
		.repeat = comboOf (*pass, o, "REPEAT", 1) != 0,
	    });
	} else if (shader == "effects/pulse") {
	    const auto& [pass, o] = passes.front ();
	    m_pulses.push_back (Pulse {
		.audio = comboOf (*pass, o, "AUDIOPROCESSING", 0),
		.blendMode = comboOf (*pass, o, "BLENDMODE", 9),
		.color = comboOf (*pass, o, "PULSECOLOR", 1) != 0,
		.alpha = comboOf (*pass, o, "PULSEALPHA", 0) != 0,
		.speed = floatOf (o, "speed", 3.0f),
		.phase = floatOf (o, "phase", 0.0f),
		.amount = floatOf (o, "amount", 1.0f),
		.power = floatOf (o, "power", 1.0f),
		.bounds = vec2Of (o, "bounds", { 0.0f, 1.0f }),
		.frequencyMin = floatOf (o, "frequencymin", 0.0f),
		.frequencyMax = floatOf (o, "frequencymax", 1.0f),
		.audioPower = floatOf (o, "audioexponent", 1.0f),
		.audioAmount = floatOf (o, "audioamount", 1.0f),
		.audioBounds = vec2Of (o, "audiobounds", { 0.5f, 1.0f }),
		.tintLow = vec3Of (o, "tintlow", glm::vec3 (1.0f)),
		.tintHigh = vec3Of (o, "tinthigh", glm::vec3 (1.0f)),
	    });
	    if (m_pulses.back ().blendMode != 9 && m_pulses.back ().blendMode != 0) {
		sLog.out ("CText '", m_text.name, "': pulse blend mode ", m_pulses.back ().blendMode, " drawn as normal");
	    }
	}
    }
}

void CText::perspectiveCoverage (std::vector<uint8_t>& pixels, int& width, int& height) {
    if (m_perspectives.empty ()) {
	return;
    }

    // WE draws the effect on its text buffer: advance width x font height, plus the padding on each side,
    // centred on the object (m_verticalOffset is where this coverage sits inside it). The result replaces
    // the coverage, so it is that buffer from here on, centred, with no extra offset
    const int W = width + 2 * static_cast<int> (std::lround (m_text.padding.x));
    const int H = std::max (1, static_cast<int> (std::lround (m_weBufferHeight)) + 2 * static_cast<int> (std::lround (m_text.padding.y)));
    // the coverage's texel (x, y) is at buffer texel (x + ox, y + oy)
    const float ox = (static_cast<float> (W) - static_cast<float> (width)) * 0.5f;
    const float oy = (static_cast<float> (H) - static_cast<float> (height)) * 0.5f + m_verticalOffset;

    std::vector<float> src (static_cast<size_t> (W) * H, 0.0f);
    const auto sample = [&] (const std::vector<float>& in, float x, float y) -> float {
	// linear filtering, texel centres at +0.5, zero outside (the buffer is cleared to transparent)
	x -= 0.5f;
	y -= 0.5f;
	const int x0 = static_cast<int> (std::floor (x)), y0 = static_cast<int> (std::floor (y));
	const float fx = x - x0, fy = y - y0;
	const auto at = [&] (int px, int py) -> float {
	    return px < 0 || py < 0 || px >= W || py >= H ? 0.0f : in[static_cast<size_t> (py) * W + px];
	};
	return (at (x0, y0) * (1 - fx) + at (x0 + 1, y0) * fx) * (1 - fy)
	    + (at (x0, y0 + 1) * (1 - fx) + at (x0 + 1, y0 + 1) * fx) * fy;
    };
    for (int y = 0; y < height; y++) {
	for (int x = 0; x < width; x++) {
	    // whole-texel placement keeps the glyphs as sharp as before; a half texel goes to the sampler
	    const float v = pixels[static_cast<size_t> (y) * width + x] / 255.0f;
	    const float bx = x + ox, by = y + oy;
	    const int ix = static_cast<int> (std::floor (bx)), iy = static_cast<int> (std::floor (by));
	    const float fx = bx - ix, fy = by - iy;
	    const auto add = [&] (int px, int py, float w) {
		if (px >= 0 && py >= 0 && px < W && py < H) {
		    src[static_cast<size_t> (py) * W + px] += v * w;
		}
	    };
	    add (ix, iy, (1 - fx) * (1 - fy));
	    add (ix + 1, iy, fx * (1 - fy));
	    add (ix, iy + 1, (1 - fx) * fy);
	    add (ix + 1, iy + 1, fx * fy);
	}
    }

    std::vector<float> dst (src.size ());
    for (const auto& p : m_perspectives) {
	// shaders/effects/perspective.vert, MODE 0: per corner a texcoord and a weight q, interpolated
	// as (uv * q, q) and divided per pixel. The four corners lie on a plane, so the bilinear
	// interpolation here is the same as the two triangles' linear one
	const glm::vec2 p3 (p.top, p.left), p2 (1 - p.top, p.right), p1 (1 - p.bottom, 1 - p.right), p0 (p.bottom, 1 - p.left);
	const float ax = p2.x - p0.x, ay = p2.y - p0.y, bx = p3.x - p1.x, by = p3.y - p1.y;
	const float cross = ax * by - ay * bx;
	const float cy = p0.y - p1.y, cx = p0.x - p1.x;
	const float s = (ax * cy - ay * cx) / cross;
	const float t = (bx * cy - by * cx) / cross;
	const float q0 = 1 / (1 - t), q1 = 1 / (1 - s), q2 = 1 / t, q3 = 1 / s;
	const auto corner = [&] (float u, float v, float q) {
	    glm::vec2 c (u - 0.5f, v - 0.5f);
	    c.x *= 0.5f / (0.5f - (v >= 0.5f ? p.bottom : p.top));
	    c.y *= 0.5f / (0.5f - (u >= 0.5f ? p.right : p.left));
	    return glm::vec3 ((c + 0.5f) * q, q);
	};
	const glm::vec3 c00 = corner (0, 0, q3), c10 = corner (1, 0, q2), c01 = corner (0, 1, q0), c11 = corner (1, 1, q1);
	for (int y = 0; y < H; y++) {
	    const float v = (y + 0.5f) / H;
	    for (int x = 0; x < W; x++) {
		const float u = (x + 0.5f) / W;
		const glm::vec3 h = glm::mix (glm::mix (c00, c10, u), glm::mix (c01, c11, u), v);
		glm::vec2 tc = glm::vec2 (h) / h.z;
		if (p.repeat) {
		    tc -= glm::floor (tc);
		}
		dst[static_cast<size_t> (y) * W + x] = sample (src, tc.x * W, tc.y * H);
	    }
	}
	std::swap (src, dst);
    }

    pixels.resize (src.size ());
    for (size_t i = 0; i < src.size (); i++) {
	pixels[i] = static_cast<uint8_t> (std::lround (std::clamp (src[i], 0.0f, 1.0f) * 255.0f));
    }
    width = W;
    height = H;
    m_verticalOffset = 0.0f;
}

void CText::blurCoverage (std::vector<uint8_t>& pixels, int& width, int& height) const {
    if (m_blurs.empty ()) {
	return;
    }

    // offsets (in texels, before the scale) and weights of common_blur.h's blur13a / blur7a / blur3a.
    // The shader samples with linear filtering at these fractional offsets, so do the same
    struct Tap {
	float offset;
	float weight;
    };
    static const std::vector<Tap> kernels[3] = {
	{ { 0.0f, 0.1976406528809576f },
	  { 1.4091998770852122f, 0.2959855056006557f },
	  { -1.4091998770852122f, 0.2959855056006557f },
	  { 3.2979348079914822f, 0.0935333619980593f },
	  { -3.2979348079914822f, 0.0935333619980593f },
	  { 5.2062900776825969f, 0.0116608059608062f },
	  { -5.2062900776825969f, 0.0116608059608062f } },
	{ { 2.3515644035337887f, 0.2028175528299753f },
	  { 0.469433779698372f, 0.4044856614512112f },
	  { -1.4091998770852121f, 0.3213933537319605f },
	  { -3.0f, 0.0713034319868530f } },
	{ { 1.0f, 0.25f }, { 0.0f, 0.5f }, { -1.0f, 0.25f } },
    };

    // grow the buffer so the blur has room to spread (WE's text buffer has 32 units of padding); the
    // quad grows with it around the same centre, so the text stays where it was
    int padX = 0, padY = 0;
    for (const auto& blur : m_blurs) {
	if (!blur.alpha) {
	    continue; // BLURALPHA 0 keeps the alpha, and the colour is one colour: nothing to see
	}
	padX += static_cast<int> (std::ceil (5.21f * std::abs (blur.scale.x))) + 1;
	padY += static_cast<int> (std::ceil (5.21f * std::abs (blur.scale.y))) + 1;
    }
    if (padX == 0 && padY == 0) {
	return;
    }

    const int w = width + 2 * padX, h = height + 2 * padY;
    std::vector<float> a (static_cast<size_t> (w) * h, 0.0f), b (a.size (), 0.0f);
    for (int y = 0; y < height; y++) {
	for (int x = 0; x < width; x++) {
	    a[static_cast<size_t> (y + padY) * w + x + padX] = pixels[static_cast<size_t> (y) * width + x] / 255.0f;
	}
    }

    // one direction: out[p] = sum weight * linear sample at p + offset * scale (zero outside)
    const auto pass = [w, h] (const std::vector<float>& in, std::vector<float>& out, const std::vector<Tap>& taps,
			      float scale, bool horizontal) {
	const int n = horizontal ? w : h, lines = horizontal ? h : w;
	for (int line = 0; line < lines; line++) {
	    const auto at = [&] (int i) -> float {
		if (i < 0 || i >= n) {
		    return 0.0f;
		}
		return horizontal ? in[static_cast<size_t> (line) * w + i] : in[static_cast<size_t> (i) * w + line];
	    };
	    for (int i = 0; i < n; i++) {
		float sum = 0.0f;
		for (const auto& tap : taps) {
		    const float position = static_cast<float> (i) + tap.offset * scale;
		    const float floor = std::floor (position);
		    const float fraction = position - floor;
		    const int base = static_cast<int> (floor);
		    sum += tap.weight * (at (base) * (1.0f - fraction) + at (base + 1) * fraction);
		}
		(horizontal ? out[static_cast<size_t> (line) * w + i] : out[static_cast<size_t> (i) * w + line]) = sum;
	    }
	}
    };

    for (const auto& blur : m_blurs) {
	if (!blur.alpha) {
	    continue;
	}
	const auto& taps = kernels[std::clamp (blur.kernel, 0, 2)];
	pass (a, b, taps, blur.scale.x, true);
	pass (b, a, taps, blur.scale.y, false);
    }

    pixels.assign (a.size (), 0);
    for (size_t i = 0; i < a.size (); i++) {
	pixels[i] = static_cast<uint8_t> (std::lround (std::clamp (a[i], 0.0f, 1.0f) * 255.0f));
    }
    width = w;
    height = h;
}

namespace {
// 1D squared Euclidean distance transform (Felzenszwalb & Huttenlocher 2012)
void edt1d (const float* f, float* d, int n, std::vector<int>& v, std::vector<float>& z) {
    int k = 0;
    v[0] = 0;
    z[0] = -std::numeric_limits<float>::infinity ();
    z[1] = std::numeric_limits<float>::infinity ();

    for (int q = 1; q < n; q++) {
	float s = 0.0f;
	while (true) {
	    const int r = v[k];
	    s = ((f[q] + static_cast<float> (q * q)) - (f[r] + static_cast<float> (r * r)))
		/ static_cast<float> (2 * q - 2 * r);
	    if (k == 0 || s > z[k]) {
		break;
	    }
	    k--;
	}
	k++;
	v[k] = q;
	z[k] = s;
	z[k + 1] = std::numeric_limits<float>::infinity ();
    }

    k = 0;
    for (int q = 0; q < n; q++) {
	while (z[k + 1] < static_cast<float> (q)) {
	    k++;
	}
	const int r = v[k];
	const float dx = static_cast<float> (q - r);
	d[q] = dx * dx + f[r];
    }
}

std::vector<float> edt2d (const std::vector<float>& src, int w, int h) {
    std::vector<float> tmp (src.size (), 0.0f);
    std::vector<float> dst (src.size (), 0.0f);
    const int maxDim = std::max (w, h);
    std::vector<int> v (static_cast<size_t> (maxDim));
    std::vector<float> z (static_cast<size_t> (maxDim + 1));
    std::vector<float> lineIn (static_cast<size_t> (maxDim));
    std::vector<float> lineOut (static_cast<size_t> (maxDim));

    for (int y = 0; y < h; y++) {
	edt1d (&src[static_cast<size_t> (y) * w], &tmp[static_cast<size_t> (y) * w], w, v, z);
    }
    for (int x = 0; x < w; x++) {
	for (int y = 0; y < h; y++) {
	    lineIn[static_cast<size_t> (y)] = tmp[static_cast<size_t> (y) * w + x];
	}
	edt1d (lineIn.data (), lineOut.data (), h, v, z);
	for (int y = 0; y < h; y++) {
	    dst[static_cast<size_t> (y) * w + x] = lineOut[static_cast<size_t> (y)];
	}
    }
    return dst;
}

float sampleBilinear (const std::vector<float>& field, int w, int h, float x, float y) {
    const float cx = std::clamp (x, 0.0f, static_cast<float> (w - 1));
    const float cy = std::clamp (y, 0.0f, static_cast<float> (h - 1));
    const int x0 = static_cast<int> (std::floor (cx));
    const int y0 = static_cast<int> (std::floor (cy));
    const int x1 = std::min (x0 + 1, w - 1);
    const int y1 = std::min (y0 + 1, h - 1);
    const float fx = cx - static_cast<float> (x0);
    const float fy = cy - static_cast<float> (y0);
    const float v00 = field[static_cast<size_t> (y0) * w + x0];
    const float v10 = field[static_cast<size_t> (y0) * w + x1];
    const float v01 = field[static_cast<size_t> (y1) * w + x0];
    const float v11 = field[static_cast<size_t> (y1) * w + x1];
    return (v00 * (1.0f - fx) + v10 * fx) * (1.0f - fy) + (v01 * (1.0f - fx) + v11 * fx) * fy;
}
} // namespace

void CText::applyTextStyle (
    std::vector<uint8_t>& pixels, int& width, int& height, std::vector<uint8_t>& shadowPixels
) const {
    // Matches WE's font.frag (BLUR_ENABLED / DROP_SHADOW_ENABLED): SampleMSDF evaluates
    // smoothstep(-halfWidth, halfWidth, sdf) with halfWidth = max(radius, 0.5) in text-buffer texels.
    const bool useBlur = m_text.blur->value->getBool ();
    const bool useShadow = m_text.dropShadow->value->getBool ();
    const float fgRadius = useBlur ? std::max (m_text.blurSize->value->getFloat (), 0.5f) : 0.0f;
    const float shRadius = useShadow ? std::max (m_text.dropShadowSize->value->getFloat (), 0.5f) : 0.0f;
    const glm::vec2 offset = useShadow ? m_text.dropShadowOffset->value->getVec2 () : glm::vec2 (0.0f);

    const int padX = static_cast<int> (std::ceil (std::max (fgRadius, shRadius + std::abs (offset.x)))) + 2;
    const int padY = static_cast<int> (std::ceil (std::max (fgRadius, shRadius + std::abs (offset.y)))) + 2;
    const int w = width + 2 * padX;
    const int h = height + 2 * padY;

    std::vector<float> padded (static_cast<size_t> (w) * h, 0.0f);
    for (int y = 0; y < height; y++) {
	for (int x = 0; x < width; x++) {
	    padded[static_cast<size_t> (y + padY) * w + x + padX]
		= static_cast<float> (pixels[static_cast<size_t> (y) * width + x]) / 255.0f;
	}
    }

    constexpr float kInf = 1e9f;
    std::vector<float> fOut (padded.size (), kInf);
    std::vector<float> fIn (padded.size (), kInf);
    for (size_t i = 0; i < padded.size (); i++) {
	if (padded[i] >= 0.5f) {
	    fOut[i] = 0.0f;
	} else {
	    fIn[i] = 0.0f;
	}
    }

    const std::vector<float> dOut = edt2d (fOut, w, h);
    const std::vector<float> dIn = edt2d (fIn, w, h);
    std::vector<float> sdf (padded.size (), 0.0f);
    for (size_t i = 0; i < padded.size (); i++) {
	if (dIn[i] > 0.0f) {
	    sdf[i] = std::sqrt (dIn[i]) - 0.5f;
	} else {
	    sdf[i] = -(std::sqrt (dOut[i]) - 0.5f);
	}
    }

    pixels.assign (padded.size (), 0);
    if (useBlur) {
	for (size_t i = 0; i < padded.size (); i++) {
	    const float cov = smoothstep (-fgRadius, fgRadius, sdf[i]);
	    pixels[i] = static_cast<uint8_t> (std::lround (std::clamp (cov, 0.0f, 1.0f) * 255.0f));
	}
    } else {
	for (size_t i = 0; i < padded.size (); i++) {
	    pixels[i] = static_cast<uint8_t> (std::lround (std::clamp (padded[i], 0.0f, 1.0f) * 255.0f));
	}
    }

    if (useShadow) {
	shadowPixels.assign (padded.size (), 0);
	for (int y = 0; y < h; y++) {
	    for (int x = 0; x < w; x++) {
		const float sd = sampleBilinear (
		    sdf, w, h, static_cast<float> (x) - offset.x, static_cast<float> (y) - offset.y
		);
		const float cov = smoothstep (-shRadius, shRadius, sd);
		shadowPixels[static_cast<size_t> (y) * w + x]
		    = static_cast<uint8_t> (std::lround (std::clamp (cov, 0.0f, 1.0f) * 255.0f));
	    }
	}
    }

    width = w;
    height = h;
}

glm::vec4 CText::pulsed (glm::vec4 color) const {
    if (m_pulses.empty ()) {
	return color;
    }

    const auto& spectrum = this->getScene ().getAudioContext ().getRecorder ().audio16;
    const float time = static_cast<float> (this->getScene ().getTime ());

    for (const auto& pulse : m_pulses) {
	float value;
	if (pulse.audio != 0) {
	    // pulse.vert CreateAudioResponse; the recorder is mono, so left, right and both are the same
	    const int lo = std::clamp (static_cast<int> (pulse.frequencyMin), 0, 15);
	    const int hi = std::clamp (static_cast<int> (pulse.frequencyMax), lo, 15);
	    float response = 0.0f;
	    for (int i = lo; i <= hi; i++) {
		response += spectrum[i];
	    }
	    response /= static_cast<float> (hi - lo + 1);
	    response = smoothstep (pulse.audioBounds.x, pulse.audioBounds.y, response);
	    value = std::clamp (std::pow (response, pulse.audioPower), 0.0f, 1.0f) * pulse.audioAmount;
	} else {
	    // pulse.frag with AUDIOPROCESSING 0 (its noise amount defaults to 0)
	    const float wave = std::sin (time * pulse.speed + (pulse.phase - 1.57079632679f)) * 0.5f + 0.5f;
	    value = std::pow (smoothstep (pulse.bounds.x, pulse.bounds.y, wave) * pulse.amount, pulse.power);
	}

	if (pulse.color) {
	    const glm::vec3 low = glm::vec3 (color) * pulse.tintLow;
	    const glm::vec3 high = glm::vec3 (color) * pulse.tintHigh;
	    // BLENDMODE 9 = add (min (low + high, 1)); anything else as normal
	    const glm::vec3 target = pulse.blendMode == 9 ? glm::min (low + high, glm::vec3 (1.0f)) : high;
	    const glm::vec3 mixed = glm::mix (low, target, value);
	    color = glm::vec4 (glm::max (mixed, glm::vec3 (0.0f)), color.a);
	}
	if (pulse.alpha) {
	    color.a *= value;
	}
    }

    return color;
}
