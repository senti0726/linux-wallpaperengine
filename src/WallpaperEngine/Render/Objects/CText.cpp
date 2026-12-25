#include "CText.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_MULTIPLE_MASTERS_H
#include <hb-ft.h>
#include <hb.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/Effect.h"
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

// the text colour and alpha; BLENDED() turns them into what GL's src-alpha blend should mix in
const char* kFragmentShader = R"glsl(
in vec2 vUV;
uniform sampler2D uTexture;
uniform vec4 uColor;
uniform vec4 uShadowColor;
uniform vec4 uOutlineColor; // a: 1 with an outline
out vec4 FragColor;
void main() {
    vec3 cov = texture(uTexture, vUV).rgb; // glyphs, shadow, glyphs with their outline
    vec3 textColor = uColor.rgb;
    float textCov = cov.r;
    if (uOutlineColor.a > 0.0) {
        textColor = mix(uOutlineColor.rgb, uColor.rgb, cov.r);
        textCov = cov.b;
    }
    if (uShadowColor.a <= 0.0) {
        FragColor = BLENDED(textColor, uColor.a * textCov);
        return;
    }
    float fgAlpha = uColor.a * textCov;
    float shAlpha = clamp(uShadowColor.a * cov.g, 0.0, 1.0) * uColor.a;
    float outAlpha = fgAlpha + shAlpha * (1.0 - fgAlpha);
    vec3 outRGB = (textColor * fgAlpha + uShadowColor.rgb * shAlpha * (1.0 - fgAlpha)) / max(outAlpha, 1e-6);
    FragColor = BLENDED(outRGB, outAlpha);
}
)glsl";

// colorBlendMode on text (3351179520's title: 11, overlay). WE draws such a text into a buffer first (see
// renderThroughEffects), which holds mix (screen, text, alpha) with alpha², and blends that like an image
// layer: mix (screen, Blend (screen, buffer), alpha²). GL's src-alpha blend does the outer mix
const char* kBlendPrelude = R"glsl(
#define CAST3(x) vec3(x)
#define saturate(x) clamp(x, 0.0, 1.0)
)glsl";
const char* kBlendTail = R"glsl(
uniform sampler2D uBackdrop;
uniform vec4 uViewport;
vec4 blendedText (vec3 text, float alpha) {
    vec3 screen = texture(uBackdrop, (gl_FragCoord.xy - uViewport.xy) / uViewport.zw).rgb;
    return vec4(ApplyBlending(BLENDMODE, screen, mix(screen, text, alpha), 1.0), alpha * alpha);
}
#define BLENDED(c, a) blendedText(c, a)
)glsl";

// the screen behind the text with alpha 0, into the text's buffer (WE's composelayer_clearalpha material)
const char* kBackdropVertexShader = R"glsl(
#version 330 core
uniform mat4 uScreen;
uniform vec2 uHalf;
out vec3 vScreen;
void main() {
    vec2 corner = vec2((gl_VertexID & 1) * 2 - 1, (gl_VertexID >> 1) * 2 - 1);
    vScreen = (uScreen * vec4(corner * uHalf, 0.0, 1.0)).xyw;
    gl_Position = vec4(corner, 0.0, 1.0);
}
)glsl";
const char* kBackdropFragmentShader = R"glsl(
#version 330 core
in vec3 vScreen;
uniform sampler2D uBackdrop;
out vec4 FragColor;
void main() {
    FragColor = vec4(texture(uBackdrop, vScreen.xy / vScreen.z * 0.5 + 0.5).rgb, 0.0);
}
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
    this->registerProperty ("brightness", *text.brightness->value);
    this->registerProperty ("origin", *text.origin->value);
    this->registerProperty ("scale", *text.scale->value);
    this->registerProperty ("visible", *text.visible->value);
    this->registerProperty ("pointSize", *text.pointSize->value);
    this->registerProperty ("text", *text.text->value);
    this->registerProperty ("size", this->m_scriptSize);
    this->registerProperty ("blur", *text.blur->value);
    this->registerProperty ("blursize", *text.blurSize->value);
    this->registerProperty ("dropshadow", *text.dropShadow->value);
    this->registerProperty ("outline", *text.outline->value);
    this->registerProperty ("outlinecolor", *text.outlineColor->value);
    this->registerProperty ("outlinethickness", *text.outlineThickness->value);
    this->registerProperty ("dropshadowcolor", *text.dropShadowColor->value);
    this->registerProperty ("dropshadowoffset", *text.dropShadowOffset->value);
    this->registerProperty ("dropshadowopacity", *text.dropShadowOpacity->value);
    this->registerProperty ("dropshadowsize", *text.dropShadowSize->value);
    // WE's script name for it (a script on it runs once, as pointSize)
    if (!text.pointSize->value->getScriptSource ().has_value ()) {
	this->registerProperty ("pointsize", *text.pointSize->value);
    }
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
		    if (setting != nullptr && (setting->value->getScriptSource ().has_value () || setting->value->getAnimation ().has_value ())) {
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
    if (m_backdropProgram != 0) {
	glDeleteProgram (m_backdropProgram);
    }
    if (m_backdrop != 0) {
	glDeleteTextures (1, &m_backdrop);
    }
    if (m_ftFace != nullptr) {
	FT_Done_Face (m_ftFace);
    }
    for (FT_Face face : m_fallbackFaces) {
	if (face != nullptr) {
	    FT_Done_Face (face);
	}
    }
    if (m_ftLibrary != nullptr) {
	FT_Done_FreeType (m_ftLibrary);
    }
}

void CText::setup () {
    // set up even when empty: another layer's script can write it later (3047405322's volume percentage)
    const auto& text = m_text.text->value->getString ();

    if (!initFreeType ()) {
	return;
    }

    m_fontPath = m_text.font;
    if (!loadEmbeddedFont (m_text.font) && !loadSystemFont ()) {
	return;
    }

    m_effectPasses = m_text.effectLayer != nullptr
	&& std::ranges::any_of (m_text.effectLayer->effects, [] (const auto& effect) {
	       return effect->effect != nullptr
		   && (effect->visible->value->getBool () || effect->visible->value->getScriptSource ().has_value ());
	   });

    m_lastPointSize = pointSize ();
    applyFontSize (m_ftFace);

    // with effect passes the layer's own last pass does the blending
    buildShader (m_effectPasses ? 0 : m_text.colorBlendMode->value->getInt ());
    // Scripted text may have an empty placeholder; use a single space so the
    // glyph texture has non-zero dimensions until the script produces a value.
    rebuildTextureFrom (text.empty () ? std::string (" ") : text);


    m_valid = m_texture != 0 && m_program != 0 && m_vao != 0;

    // with effects the effect layer owns the composite
    const bool ownsComposite = !m_effectPasses && this->getScene ().isDependency (this->getId ());

    if (m_valid && (m_effectPasses || ownsComposite)) {
	const glm::ivec2 size = layerBufferSize ();
	// float in HDR scenes, as CImage's buffers: brightness above 1 feeds the bloom (3695791724's clock glow)
	(ownsComposite ? m_composite : m_layerSource) = this->getScene ().create (
	    ownsComposite ? "_rt_imageLayerComposite_" + std::to_string (this->getId ()) + "_a"
			  : "_rt_textLayer_" + std::to_string (this->getId ()),
	    this->getScene ().getScene ().hdr ? TextureFormat_RGBA16161616f : TextureFormat_ARGB8888,
	    TextureFlags_ClampUVs, 1.0f, size, size
	);
    }
    if (m_valid && m_effectPasses) {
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
    applyFontSize (m_ftFace);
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

float CText::pointSize () const {
    // WE's own limits (FUN_1401b0410)
    return std::clamp (m_text.pointSize->value->getFloat (), 1.0f, 256.0f);
}

void CText::applyFontSize (FT_Face face) const {
    // WE rasterizes text at 300 dpi: its text buffer is pointsize * 300/72 texels per em, and the
    // object's scale chain sizes that buffer on screen. Measured against WE on 3326873240 (2026-10-29):
    // six texts with scale chains 0.11-0.52 all land at pointsize * 4.13 * chain. This used to cancel
    // the scale instead (raster at pointsize / scale), so every text came out pointsize pixels tall:
    // the date 2.2x too big, the weekday half size. Blur offsets are in these texels too.
    // The size isn't rounded to whole pixels: FT_Set_Char_Size (face, 0, pt * 64, 300, 300) as WE does
    FT_Set_Char_Size (face, 0, static_cast<FT_F26Dot6> (m_lastPointSize * 64.0f), 300, 300);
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

// For characters the scene's font lacks, letters included: 2992660460's icon font has none. WE tries Arial,
// Segoe UI Emoji, Arial Unicode, Segoe UI, its own Twemoji, Segoe UI Symbol, Microsoft YaHei, Malgun Gothic
// (table at 0x140589950, loop in FUN_1401b9330). These are the nearest ones here, without the colour emoji
// fonts; the first path that exists stands for its row
const std::vector<const char*> kFallbackFonts[] = {
    { "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf",
      "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf" },
    { "/usr/share/fonts/google-noto-sans-cjk-vf-fonts/NotoSansCJK-VF.ttc",
      "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
      "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
      "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf" },
    { "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf" },
};

// a variable font opens at its default weight, which is Thin for Noto Sans CJK
void setRegularWeight (FT_Library library, FT_Face face) {
    FT_MM_Var* axes = nullptr;
    if (!FT_HAS_MULTIPLE_MASTERS (face) || FT_Get_MM_Var (face, &axes) != 0) {
	return;
    }
    std::vector<FT_Fixed> coords (axes->num_axis);
    for (FT_UInt i = 0; i < axes->num_axis; i++) {
	coords[i] = axes->axis[i].tag == FT_MAKE_TAG ('w', 'g', 'h', 't') ? 400 << 16 : axes->axis[i].def;
    }
    FT_Set_Var_Design_Coordinates (face, axes->num_axis, coords.data ());
    FT_Done_MM_Var (library, axes);
}
} // namespace

FT_Face CText::loadFallback (size_t index) const {
    for (const auto* path : kFallbackFonts[index]) {
	FT_Face chosen = nullptr;
	if (!std::filesystem::exists (path) || FT_New_Face (m_ftLibrary, path, 0, &chosen) != 0) {
	    continue;
	}

	// a collection: take its Simplified Chinese face, else the first
	const FT_Long faces = chosen->num_faces;
	for (FT_Long i = 1; i < faces; i++) {
	    FT_Face face = nullptr;
	    if (FT_New_Face (m_ftLibrary, path, i, &face) != 0) {
		continue;
	    }
	    const std::string family = face->family_name ? face->family_name : "";
	    if (family.find (" SC") != std::string::npos) {
		FT_Done_Face (chosen);
		chosen = face;
		break;
	    }
	    FT_Done_Face (face);
	}
	setRegularWeight (m_ftLibrary, chosen);
	return chosen;
    }
    return nullptr;
}

FT_Face CText::faceFor (char32_t cp) {
    if (FT_Get_Char_Index (m_ftFace, cp) != 0) {
	return m_ftFace;
    }

    for (size_t i = 0; i < std::size (kFallbackFonts); i++) {
	if (i == m_fallbackFaces.size ()) {
	    m_fallbackFaces.push_back (this->loadFallback (i));
	}
	FT_Face face = m_fallbackFaces[i];
	if (face != nullptr && FT_Get_Char_Index (face, cp) != 0) {
	    applyFontSize (face);
	    return face;
	}
    }
    return nullptr;
}

namespace {
bool isBlank (char32_t cp) {
    return cp == U' ' || cp == U'\t' || cp == U'\r' || cp == U'\n';
}

void trimEnd (std::u32string& line) {
    while (!line.empty () && isBlank (line.back ())) {
	line.pop_back ();
    }
}

constexpr char32_t kEllipsis = U'\u2026';

void endWithEllipsis (std::u32string& line, bool ellipsis) {
    trimEnd (line);
    if (ellipsis && (line.empty () || line.back () != kEllipsis)) {
	line.push_back (kEllipsis);
    }
}
} // namespace

CText::ShapedLine CText::shapeLine (const std::u32string& line) {
    ShapedLine result;
    int pen = 0;

    // One run per font (FUN_1401b9330): blanks, joiners and code points no font has stay in the current run, and
    // those before the first run are dropped
    struct Run {
	FT_Face face;
	size_t start;
    };
    std::vector<Run> runs;
    for (size_t i = 0; i < line.size (); i++) {
	if (isBlank (line[i]) || line[i] == U'\u200D') {
	    continue;
	}
	FT_Face face = this->faceFor (line[i]);
	if (face != nullptr && (runs.empty () || runs.back ().face != face)) {
	    runs.push_back ({ face, i });
	}
    }

    for (size_t r = 0; r < runs.size (); r++) {
	const auto [face, start] = runs[r];
	const size_t end = r + 1 < runs.size () ? runs[r + 1].start : line.size ();

	// WE shapes with harfbuzz: kerning and ligatures apply, advances are unhinted (hb-ft's default)
	hb_font_t* font = hb_ft_font_create_referenced (face);
	hb_buffer_t* buffer = hb_buffer_create ();
	hb_buffer_add_utf32 (
	    buffer, reinterpret_cast<const uint32_t*> (line.data ()), static_cast<int> (line.size ()),
	    static_cast<unsigned int> (start), static_cast<int> (end - start)
	);
	hb_buffer_guess_segment_properties (buffer);
	hb_shape (font, buffer, nullptr, 0);

	unsigned int count = 0;
	const hb_glyph_info_t* infos = hb_buffer_get_glyph_infos (buffer, &count);
	const hb_glyph_position_t* positions = hb_buffer_get_glyph_positions (buffer, &count);
	for (unsigned int i = 0; i < count; i++) {
	    if (infos[i].codepoint == 0) {
		// no font has it: WE draws no missing-glyph box and leaves no gap (FUN_1401b9c50)
		continue;
	    }
	    ShapedGlyph glyph { .face = face, .index = infos[i].codepoint, .cluster = infos[i].cluster };
	    FT_Glyph outline = nullptr;
	    if (FT_Load_Glyph (face, glyph.index, FT_LOAD_NO_BITMAP) == 0 && FT_Get_Glyph (face->glyph, &outline) == 0) {
		FT_BBox box;
		FT_Glyph_Get_CBox (outline, FT_GLYPH_BBOX_PIXELS, &box);
		FT_Done_Glyph (outline);
		glyph.min = { static_cast<int> (box.xMin), static_cast<int> (box.yMin) };
		glyph.max = { static_cast<int> (box.xMax), static_cast<int> (box.yMax) };
	    }
	    const glm::ivec2 offset (positions[i].x_offset >> 6, positions[i].y_offset >> 6);
	    glyph.min += offset;
	    glyph.max += offset;
	    glyph.offset = offset;
	    glyph.pen = pen;
	    // every advance is cut to whole texels, so the rounding never adds up to a wider line
	    pen += (positions[i].x_advance >> 6) + static_cast<int> (m_text.spacing.x);
	    result.glyphs.push_back (glyph);
	}
	hb_buffer_destroy (buffer);
	hb_font_destroy (font);
    }

    for (const auto& glyph : result.glyphs) {
	result.min = glm::min (result.min, glyph.min + glm::ivec2 (glyph.pen, 0));
	result.max = glm::max (result.max, glyph.max + glm::ivec2 (glyph.pen, 0));
    }
    return result;
}

std::vector<CText::ShapedLine> CText::layoutLines (const std::string& text) {
    // FUN_1401b0410: lines break at "\n" and, with limitwidth, at the last blank before the glyph that
    // crosses maxwidth (inside the word if it has none). limitrows cuts the rest, with an ellipsis if asked
    const size_t maxRows = m_text.limitRows ? static_cast<size_t> (std::max (m_text.maxRows, 0)) : 0;
    const int maxWidth = m_text.limitWidth ? static_cast<int> (m_text.maxWidth->value->getFloat ()) : 0;
    m_lastMaxWidth = m_text.maxWidth->value->getFloat ();

    std::vector<std::u32string> lines (1);
    for (const char32_t cp : decodeUtf8 (text)) {
	if (cp == U'\n') {
	    lines.emplace_back ();
	} else if (cp >= U' ' && (cp != U' ' || !lines.back ().empty ())) {
	    // spaces at the start of a line and control characters (tabs too) take no room; wide and no-break
	    // spaces stay (measured in 2.9.23, 2026-12-14)
	    lines.back ().push_back (cp);
	}
    }
    const auto limitRows = [&] {
	if (maxRows != 0 && lines.size () > maxRows) {
	    lines.resize (maxRows);
	    endWithEllipsis (lines.back (), m_text.ellipsis);
	}
    };
    // a "\n" at the very end starts no new line
    if (lines.size () > 1 && text.ends_with ('\n')) {
	lines.pop_back ();
    }
    limitRows ();

    std::vector<ShapedLine> result;
    for (size_t l = 0; l < lines.size (); l++) {
	ShapedLine shaped = this->shapeLine (lines[l]);
	size_t over = 0;
	if (maxWidth > 0) {
	    for (over = 1; over < shaped.glyphs.size (); over++) {
		const auto& glyph = shaped.glyphs[over];
		if (glyph.pen + glyph.max.x > maxWidth && !isBlank (lines[l][glyph.cluster])) {
		    break;
		}
	    }
	}
	if (over == 0 || over >= shaped.glyphs.size ()) {
	    result.push_back (std::move (shaped));
	    continue;
	}

	const size_t cluster = std::max<size_t> (shaped.glyphs[over].cluster, 1);
	if (maxRows == 0 || l + 1 < maxRows) {
	    size_t cutAt = cluster;
	    for (size_t i = cluster; i-- > 0;) {
		if (isBlank (lines[l][i])) {
		    cutAt = i;
		    break;
		}
	    }
	    std::u32string rest = lines[l].substr (cutAt);
	    rest.erase (0, rest.find_first_not_of (U" \t\r\n"));
	    lines[l].resize (cutAt);
	    trimEnd (lines[l]);
	    lines.insert (lines.begin () + static_cast<std::ptrdiff_t> (l) + 1, rest);
	    limitRows ();
	    result.push_back (this->shapeLine (lines[l]));
	    continue;
	}

	// the last row allowed is too long
	std::u32string cut = lines[l].substr (0, cluster);
	if (m_text.ellipsis) {
	    for (size_t keep = cluster;; keep--) {
		cut = lines[l].substr (0, keep);
		endWithEllipsis (cut, true);
		shaped = this->shapeLine (cut);
		if (keep == 0 || shaped.max.x <= maxWidth) {
		    break;
		}
	    }
	} else {
	    shaped = this->shapeLine (cut);
	}
	result.push_back (std::move (shaped));
	break;
    }
    return result;
}

namespace {
// a width x height plane averaged down by `factor` on both axes
std::vector<uint8_t> shrinkPlane (const std::vector<uint8_t>& from, int width, int height, int factor) {
    const int outWidth = (width + factor - 1) / factor;
    const int outHeight = (height + factor - 1) / factor;
    std::vector<uint8_t> to (static_cast<size_t> (outWidth) * outHeight);
    for (int y = 0; y < outHeight; y++) {
	const int endY = std::min (height, (y + 1) * factor);
	for (int x = 0; x < outWidth; x++) {
	    const int endX = std::min (width, (x + 1) * factor);
	    size_t sum = 0;
	    for (int row = y * factor; row < endY; row++) {
		for (int col = x * factor; col < endX; col++) {
		    sum += from[static_cast<size_t> (row) * width + col];
		}
	    }
	    to[static_cast<size_t> (y) * outWidth + x]
		= static_cast<uint8_t> (sum / (static_cast<size_t> (endY - y * factor) * (endX - x * factor)));
	}
    }
    return to;
}
} // namespace

void CText::rebuildTextureFrom (const std::string& text) {
    // Lays the lines out, then rasterizes every glyph into a single grayscale bitmap. Lines stack one font
    // line-height apart and are aligned left, centre or right (horizontalalign) within the widest.
    //
    // Safe to call repeatedly: GL handles (texture, VAO, VBO) are reused when
    // already allocated, so dynamic/scripted text can regenerate the glyph
    // bitmap every time the rendered string changes without leaking.
    const std::vector<ShapedLine> lines = this->layoutLines (text);

    const int fontAscender = static_cast<int> (m_ftFace->size->metrics.ascender >> 6);
    const int fontDescender = static_cast<int> (m_ftFace->size->metrics.descender >> 6);
    const int lineStep
	= std::max (1, static_cast<int> (m_ftFace->size->metrics.height >> 6) + static_cast<int> (m_text.spacing.y));
    const int trailing = lineStep * (static_cast<int> (lines.size ()) - 1);

    // the glyphs' box, y up from line 0's baseline; the width is the glyphs' too, not the pen's
    int minX = 0, maxX = 1, widest = 0, top = 0, bottom = 0;
    for (size_t l = 0; l < lines.size (); l++) {
	const int drop = lineStep * static_cast<int> (l);
	minX = std::min (minX, lines[l].min.x);
	maxX = std::max (maxX, lines[l].max.x);
	widest = std::max (widest, lines[l].max.x - lines[l].min.x);
	top = std::max (top, lines[l].max.y - drop);
	bottom = std::min (bottom, lines[l].min.y - drop);
    }
    const int glyphWidth = maxX - minX;
    int height = std::max (1, top - bottom);
    std::vector<uint8_t> pixels (static_cast<size_t> (glyphWidth) * height, 0);

    for (size_t l = 0; l < lines.size (); l++) {
	const int baseline = top + lineStep * static_cast<int> (l);
	const int slack = widest - (lines[l].max.x - lines[l].min.x);
	const int lineX = (m_text.alignment == "left" ? 0 : m_text.alignment == "right" ? slack : slack / 2) - minX;

	for (const auto& glyph : lines[l].glyphs) {
	    if (FT_Load_Glyph (glyph.face, glyph.index, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP) != 0) {
		continue;
	    }

	    const auto& bmp = glyph.face->glyph->bitmap;
	    const int originX = lineX + glyph.pen + glyph.offset.x + glyph.face->glyph->bitmap_left;
	    const int originY = baseline - glyph.offset.y - glyph.face->glyph->bitmap_top;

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
	}
    }

    int width = glyphWidth;
    m_inkWidth = static_cast<float> (glyphWidth);
    // Match WE's vertical text anchoring (wallpaper64.exe FUN_140256f20 + FUN_140258050):
    // WE positions line 0's baseline from the primary face's metrics (ascender, descender,
    // height) rather than the string's tight glyph box, so strings without descenders or
    // tall glyphs keep the font's baseline. applyTextStyle pads symmetrically.
    float weBaselineY = static_cast<float> (fontAscender - trailing) * 0.5f;
    if (m_text.verticalalign == "top") {
	weBaselineY = static_cast<float> (fontAscender);
    } else if (m_text.verticalalign == "bottom") {
	weBaselineY = static_cast<float> (fontDescender - trailing);
    }
    const float ctextBaselineY = static_cast<float> (top) - static_cast<float> (height) * 0.5f;
    m_verticalOffset = weBaselineY - ctextBaselineY;
    // WE's buffer runs from the ascender down one line height per line (the line gap is below the last
    // descender), and further where a glyph sticks out
    const int bufferTop = std::max (fontAscender, top);
    const int bufferBottom = std::min (fontAscender - trailing - lineStep, bottom);
    m_weBufferHeight = static_cast<float> (bufferTop - bufferBottom);
    m_bufferOffset = weBaselineY - static_cast<float> (bufferTop + bufferBottom) * 0.5f;

    const bool useBlur = m_text.blur->value->getBool ();
    const bool useShadow = m_text.dropShadow->value->getBool ();
    m_lastBlur = useBlur;
    m_lastBlurSize = m_text.blurSize->value->getFloat ();
    const bool useOutline = outlineWidth () > 0.0f;
    m_lastOutline = outlineWidth ();
    m_lastDropShadow = useShadow;
    m_lastDropShadowSize = m_text.dropShadowSize->value->getFloat ();
    m_lastDropShadowOffset = m_text.dropShadowOffset->value->getVec2 ();

    std::vector<uint8_t> shadowPixels, outlinePixels;
    if (useBlur || useShadow || useOutline) {
	applyTextStyle (pixels, width, height, shadowPixels, outlinePixels);
    }
    m_quadSize = { static_cast<float> (width), static_cast<float> (height) };

    // a raster past the GPU's limit would not upload at all: a coarser one, stretched over the same quad
    GLint limit = 8192;
    glGetIntegerv (GL_MAX_TEXTURE_SIZE, &limit);
    if (const int longest = std::max (width, height); longest > limit) {
	const int factor = (longest + limit - 1) / limit;
	for (auto* plane : { &pixels, &shadowPixels, &outlinePixels }) {
	    if (!plane->empty ()) {
		*plane = shrinkPlane (*plane, width, height, factor);
	    }
	}
	width = (width + factor - 1) / factor;
	height = (height + factor - 1) / factor;
    }

    const bool firstUpload = (m_texture == 0);
    if (firstUpload) {
	glGenTextures (1, &m_texture);
    }
    glBindTexture (GL_TEXTURE_2D, m_texture);
    glPixelStorei (GL_UNPACK_ALIGNMENT, 1);
    if (useOutline) {
	std::vector<uint8_t> rgbPixels (pixels.size () * 3, 0);
	for (size_t i = 0; i < pixels.size (); i++) {
	    rgbPixels[3 * i] = pixels[i];
	    rgbPixels[3 * i + 1] = useShadow ? shadowPixels[i] : 0;
	    rgbPixels[3 * i + 2] = outlinePixels[i];
	}
	glTexImage2D (GL_TEXTURE_2D, 0, GL_RGB8, width, height, 0, GL_RGB, GL_UNSIGNED_BYTE, rgbPixels.data ());
    } else if (useShadow) {
	std::vector<uint8_t> rgPixels (pixels.size () * 2);
	for (size_t i = 0; i < pixels.size (); i++) {
	    rgPixels[2 * i] = pixels[i];
	    rgPixels[2 * i + 1] = shadowPixels[i];
	}
	glTexImage2D (GL_TEXTURE_2D, 0, GL_RG8, width, height, 0, GL_RG, GL_UNSIGNED_BYTE, rgPixels.data ());
    } else {
	glTexImage2D (GL_TEXTURE_2D, 0, GL_RED, width, height, 0, GL_RED, GL_UNSIGNED_BYTE, pixels.data ());
    }
    // the raster is several times the size it is drawn at (applyFontSize), and an audio
    // scale script now changes that size every frame: without mipmaps the minified glyphs shimmer
    glGenerateMipmap (GL_TEXTURE_2D);
    if (firstUpload) {
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    m_textureSize = { width, height };
    // scripts' "size": WE's buffer, before scale (they fit backgrounds to it); the padding counts only for a
    // text that needs the buffer (FUN_140258900)
    m_scriptSize.update (
	m_text.effectLayer != nullptr || m_text.colorBlendMode->value->getInt () != 0
	    ? glm::vec2 (layerBufferSize ())
	    : glm::vec2 (m_inkWidth, m_weBufferHeight),
	DynamicValue::UpdateSource::Initialization
    );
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
    buildProgram (std::string ("#version 330 core\n#define BLENDED(c, a) vec4(c, a)\n") + kFragmentShader);
}

GLuint CText::linkProgram (const char* vertex, const char* fragment) {
    GLuint vs = compileShader (GL_VERTEX_SHADER, vertex);
    GLuint fs = compileShader (GL_FRAGMENT_SHADER, fragment);
    if (vs == 0 || fs == 0) {
	if (vs) {
	    glDeleteShader (vs);
	}
	if (fs) {
	    glDeleteShader (fs);
	}
	return 0;
    }

    GLuint program = glCreateProgram ();
    glAttachShader (program, vs);
    glAttachShader (program, fs);
    glLinkProgram (program);
    glDeleteShader (vs);
    glDeleteShader (fs);

    GLint status = GL_FALSE;
    glGetProgramiv (program, GL_LINK_STATUS, &status);
    if (status != GL_TRUE) {
	char log[1024];
	glGetProgramInfoLog (program, sizeof (log), nullptr, log);
	sLog.error ("CText program link failed: ", log);
	glDeleteProgram (program);
	return 0;
    }
    return program;
}

bool CText::buildProgram (const std::string& fragment) {
    m_program = linkProgram (kVertexShader, fragment.c_str ());
    if (m_program == 0) {
	return false;
    }

    m_uMVP = glGetUniformLocation (m_program, "uMVP");
    m_uColor = glGetUniformLocation (m_program, "uColor");
    m_uShadowColor = glGetUniformLocation (m_program, "uShadowColor");
    m_uOutlineColor = glGetUniformLocation (m_program, "uOutlineColor");
    m_uTexture = glGetUniformLocation (m_program, "uTexture");
    m_uBackdrop = glGetUniformLocation (m_program, "uBackdrop");
    m_uViewport = glGetUniformLocation (m_program, "uViewport");
    return true;
}

glm::ivec4 CText::snapshotBackdrop (const glm::mat4& screen, const glm::vec2& half) {
    GLint viewport[4] = { 0, 0, 0, 0 };
    glGetIntegerv (GL_VIEWPORT, viewport);

    // only the part of the screen under the text (the whole of it if a corner is behind the camera)
    glm::vec2 low (1.0f), high (-1.0f);
    for (const glm::vec2 corner : { glm::vec2 (-1, -1), glm::vec2 (1, -1), glm::vec2 (-1, 1), glm::vec2 (1, 1) }) {
	const glm::vec4 clip = screen * glm::vec4 (corner * half, 0.0f, 1.0f);
	if (clip.w <= 0.0f) {
	    low = glm::vec2 (-1.0f);
	    high = glm::vec2 (1.0f);
	    break;
	}
	low = glm::min (low, glm::vec2 (clip) / clip.w);
	high = glm::max (high, glm::vec2 (clip) / clip.w);
    }
    const glm::vec2 full (viewport[2], viewport[3]);
    const glm::ivec2 from = glm::clamp (glm::floor ((low * 0.5f + 0.5f) * full) - 1.0f, glm::vec2 (0.0f), full);
    const glm::ivec2 to = glm::clamp (glm::ceil ((high * 0.5f + 0.5f) * full) + 1.0f, glm::vec2 (0.0f), full);
    const glm::ivec4 result (viewport[0], viewport[1], viewport[2], viewport[3]);

    GLint drawFbo = 0;
    glGetIntegerv (GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
    GLint readFbo = 0;
    glGetIntegerv (GL_READ_FRAMEBUFFER_BINDING, &readFbo);
    glBindFramebuffer (GL_READ_FRAMEBUFFER, drawFbo);

    glActiveTexture (GL_TEXTURE1);
    if (m_backdrop == 0) {
	glGenTextures (1, &m_backdrop);
	glBindTexture (GL_TEXTURE_2D, m_backdrop);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    } else {
	glBindTexture (GL_TEXTURE_2D, m_backdrop);
    }
    if (m_backdropSize != glm::ivec2 (viewport[2], viewport[3])) {
	m_backdropSize = { viewport[2], viewport[3] };
	glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, viewport[2], viewport[3], 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    if (to.x > from.x && to.y > from.y) {
	glCopyTexSubImage2D (
	    GL_TEXTURE_2D, 0, from.x, from.y, viewport[0] + from.x, viewport[1] + from.y, to.x - from.x, to.y - from.y
	);
    }
    glBindFramebuffer (GL_READ_FRAMEBUFFER, readFbo);
    return result;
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

glm::vec2 CText::anchorShift (float sceneWidth, float sceneHeight) const {
    const WallpaperState& state = this->getScene ().getState ();
    // the crop is known from the first frame on
    if (m_text.anchor == "none" || !this->getScene ().getCamera ().isOrthogonal () || state.getViewportWidth () <= 0) {
	return glm::vec2 (0.0f);
    }
    const auto has = [this] (const char* side) { return m_text.anchor.find (side) != std::string::npos; };
    const auto uvs = state.getTextureUVs ();
    // scene units the output cuts off on each side; bars (scaling "fit") have nothing to draw on, so they don't count
    const glm::vec2 start = glm::max (glm::vec2 (uvs.ustart, std::min (uvs.vstart, uvs.vend)), 0.0f);
    const glm::vec2 end = glm::max (1.0f - glm::vec2 (uvs.uend, std::max (uvs.vstart, uvs.vend)), 0.0f);
    // WE shifts by the cut of the anchored edge, and by half the difference of both edges on an axis without one
    // (FUN_140289230). Output crops are centred, so that difference is 0 here
    return glm::vec2 (
	has ("left") ? start.x * sceneWidth : has ("right") ? -end.x * sceneWidth : 0.0f,
	has ("top") ? start.y * sceneHeight : has ("bottom") ? -end.y * sceneHeight : 0.0f
    );
}

void CText::render () {
    if (!m_valid) {
	return;
    }
    // groupVisible is the copy a visibility script drives (see CObject::localTransform)
    // a hidden text that another layer samples still draws into its composite (3737268876's clock on the HUD)
    const bool feedsOthers = this->getScene ().isDependency (this->getId ());
    const bool hidden = !m_text.visible->value->getBool () || !m_text.groupVisible->value->getBool ()
	|| (feedsOthers && this->getScene ().isHiddenByParent (*this));
    if (hidden && !feedsOthers) {
	return;
    }
    // empty and no script of its own: nothing to draw until another layer's script writes it
    if (!feedsOthers && m_text.text->value->getString ().empty ()
	&& !m_text.text->value->getScriptSource ().has_value ()) {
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

    const float points = pointSize ();
    const bool styleDirty = (m_text.limitWidth && m_lastMaxWidth != m_text.maxWidth->value->getFloat ())
	|| m_lastBlur != m_text.blur->value->getBool ()
	|| (m_lastBlur && m_lastBlurSize != m_text.blurSize->value->getFloat ())
	|| m_lastOutline != outlineWidth () || m_lastDropShadow != m_text.dropShadow->value->getBool ()
	|| (m_lastDropShadow
	    && (m_lastDropShadowSize != m_text.dropShadowSize->value->getFloat ()
		|| m_lastDropShadowOffset != m_text.dropShadowOffset->value->getVec2 ()));
    if (points != m_lastPointSize) {
	m_lastPointSize = points;
	applyFontSize (m_ftFace);
	rebuildTextureFrom (renderedText);
    } else if (renderedText != m_lastRenderedText || styleDirty) {
	rebuildTextureFrom (renderedText);
    }

    // three components only: a script's {x, y, z} leaves the fourth at 0, which hid the text (3634342477's theme script)
    glm::vec4 color (m_text.color->value->getVec3 (), 1.0f);
    if (getScene ().getScene ().hdr) {
	color = glm::vec4 (glm::vec3 (color) * m_text.brightness->value->getFloat (), color.a);
    }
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
    const glm::vec2 anchorShift = this->anchorShift (scene_w, scene_h);
    const glm::vec3 gl_origin = {
	origin.x + anchorShift.x - scene_w * 0.5f,
	scene_h * 0.5f - origin.y + anchorShift.y,
	0.0f,
    };

    glm::mat4 model = glm::translate (glm::mat4 (1.0f), gl_origin);
    if (transform.angle != 0.0f) {
	// WE's angles.z turns counter-clockwise on screen; this space is y-down, so the sign flips, as in CImage
	// (3195212886's title, 2734266359's handwriting)
	model = glm::rotate (model, -transform.angle, glm::vec3 (0.0f, 0.0f, 1.0f));
    }
    model = glm::scale (model, scale);
    if (getScene ().getScene ().camera.projection.isPerspective) {
	model = this->worldMatrixYDown (m_text);
	glDisable (GL_DEPTH_TEST);
	glDisable (GL_CULL_FACE);
    }
    glm::mat4 view = getScene ().getCamera ().getProjection () * getScene ().getCamera ().getLookAt ();
    if (m_text.perspective && getScene ().getCamera ().isOrthogonal ()) {
	// seen by the same camera as perspective particles and models: turned round y it slants (2262867800's clock)
	model = this->worldMatrixYDown (m_text);
	model[3] = glm::vec4 (gl_origin.x, gl_origin.y, model[3].z, 1.0f);
	view = getScene ().getCamera ().getOverridePerspective ().first;
    }
    // horizontalalign also anchors the text at its origin: left = the text starts there, right = it
    // ends there (centre = centred, as before). 3804906814's clock/date/day sit at x=60 left-aligned and
    // came out centred on x=60, half off the screen. Shifted by the ink width, not the blur padding.
    const float shiftX = (m_text.alignment == "left" || m_text.alignment == "right")
	? m_inkWidth * 0.5f * (m_text.alignment == "left" ? 1.0f : -1.0f)
	: 0.0f;
    // a compose layer draws this text into its own buffer
    if (m_redirectFBO != nullptr) {
	view = m_redirectToTarget * view;
	glBindFramebuffer (GL_FRAMEBUFFER, m_redirectFBO->getFramebuffer ());
	glViewport (0, 0, m_redirectFBO->getRealWidth (), m_redirectFBO->getRealHeight ());
	glDisable (GL_DEPTH_TEST);
	glDisable (GL_CULL_FACE);
    }
    // where the centre of WE's text buffer lands on the screen
    const glm::mat4 bufferToScreen = view * glm::translate (model, glm::vec3 (shiftX, m_bufferOffset, 0.0f));
    if (shiftX != 0.0f || m_verticalOffset != 0.0f) {
	model = glm::translate (model, glm::vec3 (shiftX, m_verticalOffset, 0.0f));
    }

    const glm::mat4 mvp = view * model;

    const glm::vec4 shadowColor = m_text.dropShadow->value->getBool ()
	? glm::vec4 (m_text.dropShadowColor->value->getVec3 (), m_text.dropShadowOpacity->value->getFloat ())
	: glm::vec4 (0.0f);

    if (m_composite != nullptr) {
	const glm::ivec2 size = layerBufferSize ();
	if (size != glm::ivec2 (m_composite->getRealWidth (), m_composite->getRealHeight ())) {
	    m_composite->resize (size.x, size.y);
	}
	if (m_programBlendMode != 0) {
	    glDeleteProgram (m_program);
	    m_program = 0;
	    buildShader (0);
	}
	GLint target = 0, viewport[4] = { 0, 0, 0, 0 };
	glGetIntegerv (GL_DRAW_FRAMEBUFFER_BINDING, &target);
	glGetIntegerv (GL_VIEWPORT, viewport);
	drawIntoBuffer (*m_composite, glm::vec4 (glm::vec3 (color), color.a * alpha), shadowColor, bufferToScreen);
	glBindFramebuffer (GL_FRAMEBUFFER, target);
	glViewport (viewport[0], viewport[1], viewport[2], viewport[3]);
    }
    if (hidden && m_effectLayer == nullptr) {
#if !NDEBUG
	glPopDebugGroup ();
#endif /* DEBUG */
	return;
    }

    glEnable (GL_BLEND);
    // a transparent overlay keeps premultiplied coverage (CPass::setupRenderFramebuffer)
    if (this->getContext ().getApp ().getContext ().settings.render.transparent) {
	glBlendFuncSeparate (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    } else {
	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }

    // while every effect is switched off (3684196773's clock, by script) WE draws the text straight onto the scene, so its
    // alpha counts once and not three times
    const bool effectVisible = m_effectLayer != nullptr
	&& std::ranges::any_of (m_text.effectLayer->effects, [] (const auto& effect) {
	       return effect->effect != nullptr && effect->visible->value->getBool ();
	   });
    if (m_effectLayer != nullptr && (effectVisible || feedsOthers)) {
	if (m_programBlendMode != 0) {
	    glDeleteProgram (m_program);
	    m_program = 0;
	    buildShader (0);
	}
	renderThroughEffects (
	    glm::vec4 (glm::vec3 (color), color.a * alpha), shadowColor, shiftX, bufferToScreen, hidden
	);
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
	const glm::vec4 viewport (snapshotBackdrop (mvp, m_quadSize * 0.5f));
	glUniform1i (m_uBackdrop, 1);
	glUniform4f (m_uViewport, viewport.x, viewport.y, viewport.z, viewport.w);
    }
    glUniformMatrix4fv (m_uMVP, 1, GL_FALSE, glm::value_ptr (mvp));
    setStyleUniforms (glm::vec4 (glm::vec3 (color), color.a * alpha), shadowColor);

    glActiveTexture (GL_TEXTURE0);
    glBindTexture (GL_TEXTURE_2D, m_texture);
    glUniform1i (m_uTexture, 0);

    if (m_redirectFBO != nullptr) {
	beginRedirectedDraw (m_redirectAlpha);
    }
    glBindVertexArray (m_vao);
    glDrawArrays (GL_TRIANGLES, 0, 6);
    glBindVertexArray (0);
    if (m_redirectFBO != nullptr) {
	endRedirectedDraw ();
    }
#if !NDEBUG
    glPopDebugGroup ();
#endif /* DEBUG */
}

float CText::outlineWidth () const {
    // WE FUN_140289df0
    return m_text.outline->value->getBool () ? std::max (m_text.outlineThickness->value->getFloat (), 1.0f) : 0.0f;
}

void CText::setStyleUniforms (const glm::vec4& color, const glm::vec4& shadowColor) const {
    const glm::vec4 outline (m_text.outlineColor->value->getVec3 (), m_lastOutline > 0.0f ? 1.0f : 0.0f);
    glUniform4f (m_uColor, color.r, color.g, color.b, color.a);
    glUniform4f (m_uShadowColor, shadowColor.r, shadowColor.g, shadowColor.b, shadowColor.a);
    glUniform4f (m_uOutlineColor, outline.r, outline.g, outline.b, outline.a);
}

glm::ivec2 CText::layerBufferSize () const {
    GLint limit = 8192;
    glGetIntegerv (GL_MAX_TEXTURE_SIZE, &limit);
    const glm::ivec2 size (glm::round (glm::vec2 (m_inkWidth, m_weBufferHeight) + 2.0f * glm::min (m_text.padding, 512.0f)));
    return glm::clamp (size, glm::ivec2 (1), glm::ivec2 (limit));
}

void CText::renderThroughEffects (
    const glm::vec4& color, const glm::vec4& shadowColor, const float shiftX, const glm::mat4& bufferToScreen,
    const bool hidden
) {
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
    if (layer.visible->value->getBool () == hidden) {
	layer.visible->value->update (!hidden, source);
    }
    m_effectLayer->setLayerOffset ({ shiftX, -m_bufferOffset });

    drawIntoBuffer (*m_layerSource, color, shadowColor, bufferToScreen);

    if (m_redirectFBO != nullptr) {
	// this layer's own matrices are screen ones, so it takes the same mapping
	m_effectLayer->renderInto (m_redirectFBO, m_redirectToTarget, m_redirectAlpha);
    } else {
	m_effectLayer->render ();
    }
}

void CText::drawIntoBuffer (
    const CFBO& buffer, const glm::vec4& color, const glm::vec4& shadowColor, const glm::mat4& bufferToScreen
) {
    const glm::ivec2 size (buffer.getRealWidth (), buffer.getRealHeight ());

    // the glyph quad into the buffer, texel on texel (the coverage can be odd where the buffer is even)
    const glm::vec2 half = glm::vec2 (size) * 0.5f;
    const glm::vec2 corner = glm::round (half + glm::vec2 (0.0f, m_verticalOffset - m_bufferOffset) - m_quadSize * 0.5f);
    const glm::vec2 centre = corner + m_quadSize * 0.5f - half;
    const glm::mat4 mvp = glm::translate (
	glm::scale (glm::mat4 (1.0f), glm::vec3 (1.0f / half.x, 1.0f / half.y, 1.0f)), glm::vec3 (centre, 0.0f)
    );

    if (m_backdropProgram == 0) {
	m_backdropProgram = linkProgram (kBackdropVertexShader, kBackdropFragmentShader);
    }
    snapshotBackdrop (bufferToScreen, half);

    glBindFramebuffer (GL_FRAMEBUFFER, buffer.getFramebuffer ());
    glViewport (0, 0, size.x, size.y);
    glColorMask (true, true, true, true);
    glDisable (GL_BLEND);
    glDisable (GL_DEPTH_TEST);
    glDisable (GL_CULL_FACE);

    // WE starts the buffer as the screen behind the text with alpha 0 (FUN_140257c30), so what an effect
    // spreads past the glyphs takes the background's colour, then blends the glyphs in, alpha included
    glBindVertexArray (m_vao);
    glUseProgram (m_backdropProgram);
    glUniformMatrix4fv (
	glGetUniformLocation (m_backdropProgram, "uScreen"), 1, GL_FALSE, glm::value_ptr (bufferToScreen)
    );
    glUniform2f (glGetUniformLocation (m_backdropProgram, "uHalf"), half.x, half.y);
    glUniform1i (glGetUniformLocation (m_backdropProgram, "uBackdrop"), 1);
    glDrawArrays (GL_TRIANGLE_STRIP, 0, 4);

    glEnable (GL_BLEND);
    glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram (m_program);
    glUniformMatrix4fv (m_uMVP, 1, GL_FALSE, glm::value_ptr (mvp));
    setStyleUniforms (color, shadowColor);
    glActiveTexture (GL_TEXTURE0);
    glBindTexture (GL_TEXTURE_2D, m_texture);
    glUniform1i (m_uTexture, 0);
    glDrawArrays (GL_TRIANGLES, 0, 6);
    glBindVertexArray (0);
    glDisable (GL_BLEND);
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
    std::vector<uint8_t>& pixels, int& width, int& height, std::vector<uint8_t>& shadowPixels,
    std::vector<uint8_t>& outlinePixels
) const {
    // Matches WE's font.frag (OUTLINE_ENABLED / BLUR_ENABLED / DROP_SHADOW_ENABLED): SampleMSDF evaluates
    // smoothstep(-halfWidth, halfWidth, sdf) with halfWidth = max(radius, 0.5) in text-buffer texels.
    const bool useBlur = m_text.blur->value->getBool ();
    const bool useShadow = m_text.dropShadow->value->getBool ();
    const float fgRadius = useBlur ? std::max (m_text.blurSize->value->getFloat (), 0.5f) : 0.0f;
    const float shRadius = useShadow ? std::max (m_text.dropShadowSize->value->getFloat (), 0.5f) : 0.0f;
    const glm::vec2 offset = useShadow ? m_text.dropShadowOffset->value->getVec2 () : glm::vec2 (0.0f);

    const float outline = outlineWidth ();
    const int padX
	= static_cast<int> (std::ceil (outline + std::max (fgRadius, shRadius + std::abs (offset.x)))) + 2;
    const int padY
	= static_cast<int> (std::ceil (outline + std::max (fgRadius, shRadius + std::abs (offset.y)))) + 2;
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
	    const float cov = glm::smoothstep (-fgRadius, fgRadius, sdf[i]);
	    pixels[i] = static_cast<uint8_t> (std::lround (std::clamp (cov, 0.0f, 1.0f) * 255.0f));
	}
    } else {
	for (size_t i = 0; i < padded.size (); i++) {
	    pixels[i] = static_cast<uint8_t> (std::lround (std::clamp (padded[i], 0.0f, 1.0f) * 255.0f));
	}
    }

    if (outline > 0.0f) {
	outlinePixels.assign (padded.size (), 0);
	for (size_t i = 0; i < padded.size (); i++) {
	    const float cov = useBlur ? glm::smoothstep (-fgRadius, fgRadius, sdf[i] + outline)
				      : std::max (sdf[i] + outline + 0.5f, padded[i]);
	    outlinePixels[i] = static_cast<uint8_t> (std::lround (std::clamp (cov, 0.0f, 1.0f) * 255.0f));
	}
    }

    if (useShadow) {
	shadowPixels.assign (padded.size (), 0);
	for (int y = 0; y < h; y++) {
	    for (int x = 0; x < w; x++) {
		const float sd = sampleBilinear (
		    sdf, w, h, static_cast<float> (x) - offset.x, static_cast<float> (y) - offset.y
		);
		const float cov = glm::smoothstep (-shRadius, shRadius, sd + outline);
		shadowPixels[static_cast<size_t> (y) * w + x]
		    = static_cast<uint8_t> (std::lround (std::clamp (cov, 0.0f, 1.0f) * 255.0f));
	    }
	}
    }

    width = w;
    height = h;
}
