#include <sstream>
#include "ShaderUnit.h"
#include "WallpaperEngine/Render/ShadowMap.h"

#include "WallpaperEngine/Logging/Log.h"
#include <cctype>
#include <exception>
#include <regex>
#include <set>
#include <stack>
#include <string>
#include <utility>
#include <vector>

#include "GLSLContext.h"
#include "WallpaperEngine/Assets/AssetLoadException.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariable.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariableFloat.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariableInteger.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariableVector2.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariableVector3.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariableVector4.h"

#include "WallpaperEngine/Data/Builders/VectorBuilder.h"
#include "WallpaperEngine/FileSystem/Container.h"

#define SHADER_HEADER(filename)                                                                                        \
    "#version 330\n"                                                                                                   \
    /* HLSL lets a float be swizzled (g.xxxx), GLSL only with this */                                                  \
    "#extension GL_ARB_shading_language_420pack : enable\n"                                                            \
    "// ======================================================\n"                                                      \
    "// Processed shader "                                                                                             \
	+ filename                                                                                                     \
	+ "\n"                                                                                                         \
	  "// ======================================================\n"                                                \
	  "precision highp float;\n"                                                                                   \
	  "#define mul(x, y) ((y) * (x))\n"                                                                            \
	  "#define max(x, y) max (y, x)\n"                                                                             \
	  "#define lerp mix\n"                                                                                         \
	  "#define frac fract\n"                                                                                       \
	  "#define CAST2(x) (vec2(x))\n"                                                                               \
	  "#define CAST3(x) (vec3(x))\n"                                                                               \
	  "#define CAST4(x) (vec4(x))\n"                                                                               \
	  "#define CAST3X3(x) (mat3(x))\n"                                                                             \
	  "#define CASTI(x) (int(x))\n"                                                                                \
	  "#define CASTU(x) (uint(x))\n"                                                                               \
	  "#define CASTF(x) (float(x))\n"                                                                              \
	  "#define CAST4U(x) (uvec4(x))\n"                                                                             \
	  "#define float2 vec2\n"                                                                                      \
	  "#define float3 vec3\n"                                                                                      \
	  "#define float4 vec4\n"                                                                                      \
	  "#define int2 ivec2\n"                                                                                       \
	  "#define int3 ivec3\n"                                                                                       \
	  "#define int4 ivec4\n"                                                                                       \
	  "#define saturate(x) (clamp(x, 0.0, 1.0))\n"                                                                 \
	  "#define texSample2D texture\n"                                                                              \
	  "#define texSample2DLod textureLod\n"                                                                        \
	  "#define log10(x) (log2(x) * 0.301029995663981)\n"                                                           \
	  "#define atan2 atan\n"                                                                                       \
	  "#define fmod(x, y) ((x)-(y)*trunc((x)/(y)))\n"                                                              \
	  "#define ddx dFdx\n"                                                                                         \
	  "#define ddy(x) dFdy(-(x))\n"                                                                                \
	  "#define GLSL 1\n\n";
#define FRAGMENT_SHADER_DEFINES                                                                                        \
    "out vec4 out_FragColor;\n"                                                                                        \
    "#define gl_Position gl_FragCoord\n" /* HLSL SV_Position in a pixel shader is the pixel position */              \
    "#define varying in\n"
#define VERTEX_SHADER_DEFINES                                                                                          \
    "#define attribute in\n"                                                                                           \
    "#define varying out\n"
#define DEFINE_COMBO(name, value) "#define " + name + " " + std::to_string (value) + "\n";

using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Data::Builders;
using namespace WallpaperEngine::Render::Shaders;

ShaderUnit::ShaderUnit (
    const GLSLContext::UnitType type, std::string file, std::string content, const AssetLocator& assetLocator,
    const ShaderConstantMap& constants, const TextureMap& passTextures, const TextureMap& overrideTextures,
    const ComboMap& combos, const ComboMap& overrideCombos
) :
    m_type (type), m_file (std::move (file)), m_content (std::move (content)), m_combos (combos),
    m_overrideCombos (overrideCombos), m_constants (constants), m_passTextures (passTextures),
    m_overrideTextures (overrideTextures), m_link (nullptr), m_assetLocator (assetLocator) {
    // pre-process the shader so the units are clear
    this->preprocess ();
}

void ShaderUnit::preprocess () {
    this->m_preprocessed = this->m_content;
    this->m_includes = "";

    this->preprocessIncludes ();
    this->preprocessRequires ();
    this->preprocessVariables ();

    // replace gl_FragColor with the equivalent
    const std::string from = "gl_FragColor";
    const std::string to = "out_FragColor";

    size_t start_pos = 0;
    while ((start_pos = this->m_preprocessed.find (from, start_pos)) != std::string::npos) {
	this->m_preprocessed.replace (start_pos, from.length (), to);
	start_pos += to.length (); // Handles case where 'to' is a substring of 'from'
    }

    // workshop shaders WE accepts but GLSL doesn't:
    // "varying vec4 v_Size.xy;" (a swizzle in the declaration, workshop 3676150801 frame_builder.frag)
    static const std::regex swizzledVarying (R"(\bvarying\s+(\w+)\s+(\w+)\.[xyzwrgba]{1,4}\s*;)");
    this->m_preprocessed = std::regex_replace (this->m_preprocessed, swizzledVarying, "varying $1 $2;");
    // the shader's own log10 () under "#if GLSL" would be expanded by our log10 macro: drop the macro first
    static const std::regex ownLog10 (R"((^|\n)([ \t]*(?:float|vec[234])\s+log10\s*\())");
    this->m_preprocessed = std::regex_replace (this->m_preprocessed, ownLog10, "$1#undef log10\n$2");
    // WE packs the audio spectrum as vec4s on Windows: "g_AudioSpectrum64Left[id / 4][id % 4]" is element id
    static const std::regex packedSpectrum (
	R"((\bg_AudioSpectrum\d+\w*)\[\s*(\w+)\s*/\s*4\s*\]\s*\[\s*\2\s*%\s*4\s*\])");
    this->m_preprocessed = std::regex_replace (this->m_preprocessed, packedSpectrum, "$1[int ($2)]");
    // a variable called "input", a reserved word in GLSL (3737268876's own effects/blend.frag)
    static const std::regex inputVariable (R"(\b(?:float|int|bool|[biu]?vec[234]|mat[234])\s+input\b)");
    if (std::regex_search (this->m_preprocessed, inputVariable)) {
	static const std::regex input (R"(\binput\b)");
	this->m_preprocessed = std::regex_replace (this->m_preprocessed, input, "input_");
    }
    // genericropeparticle.vert without a geometry shader (WE draws ropes with one): a missing bracket moves the rope
    // half its width aside and by (-1, -1, -1), one pixel in a flat scene but a whole unit in a 3D one (3696819731's
    // wing trails flew above the plane). ROPE_FROM_EYE faces each piece to the eye, as the geometry shader does
    const auto swap = [this] (const std::string_view line, const std::string_view with) {
	if (const auto at = this->m_preprocessed.find (line); at != std::string::npos) {
	    this->m_preprocessed.replace (at, line.length (), with);
	}
    };
    if (this->m_type == GLSLContext::UnitType_Vertex && this->m_file.find ("genericropeparticle") != std::string::npos) {
	swap ("position += right * uvs.x * 2.0 - 1.0;", "position += right * (uvs.x * 2.0 - 1.0);");
	swap (
	    // with its tab: the include has the same line, commented out
	    "\tvec3 eyeDirection = mul(g_OrientationForward, CAST3X3(g_ModelMatrixInverse));",
	    "\n#if ROPE_FROM_EYE\n"
	    "vec3 eyeDirection = normalize(mul(vec4(g_EyePosition, 1.0), g_ModelMatrixInverse).xyz - (startPosition + endPosition) * 0.5);\n"
	    "#else\n"
	    "vec3 eyeDirection = mul(g_OrientationForward, CAST3X3(g_ModelMatrixInverse));\n"
	    "#endif\n"
	);
    }
}

void ShaderUnit::preprocessVariables () {
    size_t start = 0, end = 0;
    while ((end = this->m_preprocessed.find ('\n', start)) != std::string::npos) {
	// Extract a line from the string
	std::string line = this->m_preprocessed.substr (start, end - start);
	const size_t combo = line.find ("// [COMBO] ");
	const size_t uniform = std::min (line.find ("uniform "), line.find ("uniform\t"));
	// "//{" without the space counts too (3244466773's dot pattern kept alpha at 0)
	const size_t comment = std::min (line.find ("// "), line.find ("//{"));
	const size_t semicolon = line.find (';');

	if (combo != std::string::npos) {
	    this->parseComboConfiguration (line.substr (combo + strlen ("// [COMBO] ")), 0);
	} else if (
	    uniform != std::string::npos && comment != std::string::npos && semicolon != std::string::npos &&
	    // this check ensures that the comment is after the semicolon (so it's not a commented-out line)
	    // this needs further refining as it's not taking into account block comments
	    semicolon < comment
	) {
	    // uniforms with comments should never have a value assigned, use this fact to detect the required parts
	    // the last two words before the semicolon are type and name, with any run of spaces or tabs between them
	    // (3643916956's circle has "uniform vec2  u_center;" and its centre stayed at 0 0)
	    std::istringstream words (line.substr (0, semicolon));
	    std::string word, type, name;

	    while (words >> word) {
		type = std::move (name);
		name = std::move (word);
	    }

	    if (!type.empty ()) {
		this->parseParameterConfiguration (type, name, line.substr (comment + 2));
	    }
	}

	// Move to the next line
	start = end + 1;
    }
}

// The #if/#elif/#else chain open at pos in src, as directive lines (earlier branches left empty), plus one #endif per
// open block. Includes are moved before main, so one written inside a conditional must take its conditions along:
// genericparticle.frag (WE 2026-12) includes common_softblending.h under #if SOFTBLENDING, and that file uses a
// sampler #defined only in the same block; hoisted bare, it fails to compile and every particle using it is dropped.
static std::pair<std::string, std::string> enclosingConditions (const std::string& src, size_t pos) {
    std::vector<std::string> blocks;
    size_t lineStart = 0;

    while (lineStart < pos) {
	size_t lineEnd = src.find ('\n', lineStart);

	if (lineEnd == std::string::npos || lineEnd > pos)
	    lineEnd = pos;

	const size_t first = src.find_first_not_of (" \t", lineStart);

	if (first != std::string::npos && first < lineEnd && src [first] == '#') {
	    const std::string line = src.substr (first, lineEnd - first);

	    if (line.compare (0, 3, "#if") == 0)
		blocks.push_back (line + "\n");
	    else if ((line.compare (0, 5, "#elif") == 0 || line.compare (0, 5, "#else") == 0) && !blocks.empty ())
		blocks.back () += line + "\n";
	    else if (line.compare (0, 6, "#endif") == 0 && !blocks.empty ())
		blocks.pop_back ();
	}

	lineStart = lineEnd + 1;
    }

    std::string open, close;

    for (const auto& block : blocks) {
	open += block;
	close += "#endif\n";
    }

    return {open, close};
}

// Start of the first top-level statement or function in src that uses a name the includes define, or npos. The includes
// normally go after the last uniform/varying, and a shader can declare varyings below functions that already use
// M_PI (3462491575's auto_sway.vert, whose second half sits in "#if AA_VERSION == 3").
static size_t firstUseOfIncludes (const std::string& src, const std::string& includes) {
    static const std::regex definition (
	R"((?:^|\n)[ \t]*(?:#define[ \t]+(\w+)|(?:void|bool|int|float|[biu]?vec[234]|mat[234](?:x[234])?|float[234](?:x[234])?)[ \t]+(\w+)[ \t]*\())"
    );
    std::set<std::string> names;

    for (std::sregex_iterator it (includes.begin (), includes.end (), definition), last; it != last; ++it)
	names.insert ((*it) [1].matched ? (*it) [1].str () : (*it) [2].str ());
    // a name the shader defines itself says nothing about the includes
    for (std::sregex_iterator it (src.begin (), src.end (), definition), last; it != last; ++it)
	names.erase ((*it) [1].matched ? (*it) [1].str () : (*it) [2].str ());

    const auto isWord = [] (char c) { return std::isalnum (static_cast<unsigned char> (c)) || c == '_'; };
    size_t lineStart = 0, statement = std::string::npos;
    int depth = 0;

    for (size_t i = 0; i < src.size ();) {
	const char c = src [i];

	if (c == '\n') {
	    lineStart = ++i;
	} else if (std::isspace (static_cast<unsigned char> (c))) {
	    i++;
	} else if (src.compare (i, 2, "//") == 0) {
	    i = std::min (src.find ('\n', i), src.size ());
	} else if (c == '#' && src.find_first_not_of (" \t", lineStart) == i) {
	    // to the end of the directive, over the lines a trailing backslash continues it on
	    do {
		i = std::min (src.find ('\n', i + 1), src.size ());
	    } while (i < src.size ()
		     && (src [i - 1] == '\\' || (src [i - 1] == '\r' && src [i - 2] == '\\')));
	} else if (src.compare (i, 2, "/*") == 0) {
	    const size_t close = src.find ("*/", i + 2);
	    i = close == std::string::npos ? src.size () : close + 2;
	} else {
	    if (statement == std::string::npos)
		statement = lineStart;

	    if (isWord (c)) {
		const size_t word = i;
		while (i < src.size () && isWord (src [i]))
		    i++;
		if (names.contains (src.substr (word, i - word)))
		    return statement;
		continue;
	    }

	    if (c == '{')
		depth++;
	    else if (c == '}')
		depth = std::max (depth - 1, 0);
	    if (depth == 0 && (c == ';' || c == '}'))
		statement = std::string::npos;
	    i++;
	}
    }

    return std::string::npos;
}

// src with its comments blanked out, same length and line breaks
static std::string blankComments (std::string src) {
    for (size_t i = 0; i + 1 < src.size ();) {
	if (src [i] != '/' || (src [i + 1] != '/' && src [i + 1] != '*')) {
	    i++;
	    continue;
	}

	const bool line = src [i + 1] == '/';
	const size_t close = src.find (line ? "\n" : "*/", i + 2);
	const size_t stop = close == std::string::npos ? src.size () : close + (line ? 0 : 2);

	for (; i < stop; i++) {
	    if (src [i] != '\n')
		src [i] = ' ';
	}
    }

    return src;
}

// A macro the shader defines after its #include lines replaces the include's one in WE (HLSL only warns), but here the
// includes land below it, where GLSL rejects the second definition: 3577764342's audio.frag has its own M_PI_2, half pi,
// while common.h's is two pi. Drop the shader's macros before the includes and define them again after.
// limit is where the includes go in src, lastInclude the shader's last #include line.
static void keepOwnMacros (const std::string& src, size_t lastInclude, size_t limit, std::string& includes) {
    static const std::regex definition (R"((?:^|\n)[ \t]*#[ \t]*define[ \t]+(\w+))");
    const std::string code = blankComments (src.substr (0, limit));
    const std::string includeCode = blankComments (includes);
    std::set<std::string> names;
    std::string drop, restore;

    for (std::sregex_iterator it (includeCode.begin (), includeCode.end (), definition), last; it != last; ++it)
	names.insert ((*it) [1].str ());

    for (std::sregex_iterator it (code.begin (), code.end (), definition), last; it != last; ++it) {
	const std::string name = (*it) [1].str ();
	const size_t hash = code.find ('#', it->position ());

	if (hash < lastInclude || !names.contains (name))
	    continue;

	size_t lineEnd = code.find ('\n', hash);

	// a macro can go on over several lines
	while (lineEnd != std::string::npos) {
	    const size_t before = code.find_last_not_of (" \t\r", lineEnd - 1);
	    if (before == std::string::npos || code [before] != '\\')
		break;
	    lineEnd = code.find ('\n', lineEnd + 1);
	}

	const auto [open, close] = enclosingConditions (code, hash);
	drop += "#undef " + name + "\n";
	restore += open + "#undef " + name + "\n"
	    + code.substr (hash, lineEnd == std::string::npos ? std::string::npos : lineEnd - hash) + "\n" + close;
    }

    if (!drop.empty ())
	includes = drop + includes + "\n" + restore;
}

void ShaderUnit::preprocessIncludes () {
    size_t start = 0, end = 0, lastInclude = 0;
    // prepare the include content
    while ((start = this->m_preprocessed.find ("#include", end)) != std::string::npos) {
	// TODO: CHECK FOR ERRORS HERE, MALFORMED INCLUDES WILL NOT BE PROPERLY HANDLED
	const size_t quoteStart = this->m_preprocessed.find_first_of ('"', start) + 1;
	const size_t quoteEnd = this->m_preprocessed.find_first_of ('"', quoteStart);
	const std::string filename = this->m_preprocessed.substr (quoteStart, quoteEnd - quoteStart);

	// some includes might not be present
	// and that should not be treated as an error mainly because these could come from
	// commented out content
	std::string content;

	try {
	    content += "// begin of include from file ";
	    content += filename;
	    content += "\n";
	    content += this->m_assetLocator.includeShader (filename);
	    content += "\n// end of included from file ";
	    content += filename;
	    content += "\n";
	} catch (AssetLoadException&) {
	    content += "// tried including file ";
	    content += filename;
	    content += " but was not found\n";
	}

	const auto [open, close] = enclosingConditions (this->m_preprocessed, start);

	// replace the first two letters with a comment so the filelength doesn't change
	this->m_preprocessed = this->m_preprocessed.replace (start, 2, "//");

	this->m_includes += open + content + close;

	lastInclude = start;

	// go to the end of the line
	end = start;
    }

    // ensure the included files do not include other files
    end = 0;

    // then apply includes in-place
    while ((start = this->m_includes.find ("#include", end)) != std::string::npos) {
	const size_t lineEnd = this->m_includes.find_first_of ('\n', start);
	// TODO: CHECK FOR ERRORS HERE, MALFORMED INCLUDES WILL NOT BE PROPERLY HANDLED
	const size_t quoteStart = this->m_includes.find_first_of ('"', start) + 1;
	const size_t quoteEnd = this->m_includes.find_first_of ('"', quoteStart);
	const std::string filename = this->m_includes.substr (quoteStart, quoteEnd - quoteStart);

	// some includes might not be present
	// and that should not be treated as an error mainly because these could come from
	// commented out content
	std::string content;

	try {
	    content = "// begin of include from file ";
	    content += filename;
	    content += "\n";
	    content += this->m_assetLocator.includeShader (filename);
	    content += "\n// end of included from file ";
	    content += filename;
	    content += "\n";
	} catch (AssetLoadException&) {
	    content = "// tried including file ";
	    content += filename;
	    content += " but was not found\n";
	}

	// file contents ready, replace things
	this->m_includes = this->m_includes.replace (start, lineEnd - start, content);

	// go back to the beginning of the line to properly continue detecting things
	end = start;
    }

    // search for the main function and add the includes before that for now
    end = 0;
    bool includesAdded = false;

    // finally, try to place the include contents before the main function
    while ((start = this->m_preprocessed.find (" main", end)) != std::string::npos) {
	char value = this->m_preprocessed.at (start + 5);

	end = start + 5;

	if (value != ' ' && value != '(') {
	    continue;
	}

	// main located, search for uniforms and find the latest one available
	size_t lastAttribute = this->m_preprocessed.rfind ("attribute", start);
	size_t lastVarying = this->m_preprocessed.rfind ("varying", start);
	size_t lastUniform = this->m_preprocessed.rfind ("uniform", start);
	size_t latest = lastAttribute;

	if (latest == std::string::npos) {
	    latest = lastVarying;
	} else if (latest < lastVarying && lastVarying != std::string::npos) {
	    latest = lastVarying;
	}

	if (latest == std::string::npos) {
	    latest = lastUniform;
	} else if (latest < lastUniform && lastUniform != std::string::npos) {
	    latest = lastUniform;
	}

	if (latest < start) {
	    // find the end of the current line
	    latest = this->m_preprocessed.find ('\n', latest);
	} else {
	    // find the end of the previous line
	    latest = this->m_preprocessed.rfind ('\n', start);
	}

	if (const size_t use = firstUseOfIncludes (this->m_preprocessed, this->m_includes); use > 0 && use < latest) {
	    sLog.out ("Includes are used above the last declaration, placing them higher in shader ", this->m_file);
	    latest = use - 1;
	}

	// update the function start to point to the end of the previous line
	// as this will be used to determine the position of the includes
	start = this->m_preprocessed.rfind ('\n', start);

	// keeps track of the start and end of ifdefs to look for the right
	// place to put the includes in
	std::stack<size_t> ifdefStack;

	// start looking for #if and #endif results and add to the stack so we find the start of the current chain of
	// ifdefs and use that as point

	// for this we'll use regex
	const std::regex ifdef (R"((#if|#endif))");
	std::smatch match;
	size_t current = 0;

	while (
	    std::regex_search (this->m_preprocessed.cbegin () + current, this->m_preprocessed.cend (), match, ifdef)) {
	    current += match.position ();

	    // if it's opening an #ifdef keep track of the start of the block
	    // and that's it
	    if (this->m_preprocessed.substr (current, 3) == "#if") {
		// go to the next character so the regex doesn't match with the same thing again
		ifdefStack.push (current++);
		continue;
	    }

	    // go to the next character so the regex doesn't match with the same thing again
	    current++;

	    // most likely a syntax error, but we'll ignore it for now...
	    if (ifdefStack.empty ()) {
		continue;
	    }

	    size_t stackStart = ifdefStack.top ();
	    ifdefStack.pop ();

	    if (latest > stackStart && latest <= current) {
		// The insertion point is inside a conditional block.
		// Move to BEFORE the #if so includes are available to all branches
		// (e.g. genericropeparticle.vert has #if GS_ENABLED wrapping two main() functions).
		size_t beforeIfdef = this->m_preprocessed.rfind ('\n', stackStart);
		latest = (beforeIfdef != std::string::npos) ? beforeIfdef : 0;
	    }
	}

	// no more matches, get the one that happens the earliest
	// TODO: IS THIS GOOD ENOUGH? MAYBE WE SHOULD BE GETTING THE FIRST #IF BLOCK INSTEAD?
	latest = std::min (latest, start);

	keepOwnMacros (this->m_preprocessed, lastInclude, latest + 1, this->m_includes);

	// finally insert it there
	this->m_preprocessed.insert (latest + 1, this->m_includes + '\n');
	includesAdded = true;
	break;
    }

    if (!includesAdded) {
	sLog.exception ("Could not find where to place includes for shader unit ", this->m_file);
    }
}

void ShaderUnit::preprocessRequires () {
    size_t start = 0, end = 0;

    while ((start = this->m_preprocessed.find ("#require", end)) != std::string::npos) {
	const size_t lineEnd = this->m_preprocessed.find_first_of ('\n', start);

	const size_t nameStart = start + std::string ("#require ").length ();

	if (nameStart >= lineEnd) {
	    sLog.error ("Malformed #require directive (no module name) in shader ", this->m_file);
	    end = lineEnd;
	    continue;
	}

	std::string moduleName = this->m_preprocessed.substr (nameStart, lineEnd - nameStart);

	while (!moduleName.empty () && (moduleName.back () == ' ' || moduleName.back () == '\r')) {
	    moduleName.pop_back ();
	}

	if (moduleName.empty ()) {
	    sLog.error ("Malformed #require directive (empty module name) in shader ", this->m_file);
	    end = lineEnd;
	    continue;
	}

	sLog.out ("Resolving require module: ", moduleName, " in shader ", this->m_file);

	std::string moduleCode = this->resolveRequireModule (moduleName);

	// comment out the #require directive
	this->m_preprocessed = this->m_preprocessed.replace (start, 2, "//");

	if (!moduleCode.empty ()) {
	    // insert the generated code directly into m_preprocessed at the #require location
	    // (m_includes was already consumed by preprocessIncludes, so appending there would be lost)
	    this->m_preprocessed.insert (start, moduleCode);
	    end = start + moduleCode.length ();
	} else {
	    end = lineEnd;
	}
    }
}

std::string ShaderUnit::resolveRequireModule (const std::string& moduleName) const {
    if (moduleName == "LightingV1") {
	return this->generateLightingV1 ();
    }

    sLog.error ("Unknown #require module: ", moduleName, " in shader ", this->m_file);
    return "";
}

std::string ShaderUnit::generateLightingV1 () const {
    // WE generates PerformLighting_V1 per scene from its light counts: one unrolled block per light
    // (template text recovered from wallpaper64.exe, no-shadow form for every light). The counts come in as
    // the LIGHTS_* combos CPass sets from the scene; none = no dynamic light, only the caller's ambient
    auto count = [this] (const std::string& name) {
	if (const auto it = this->m_overrideCombos.find (name); it != this->m_overrideCombos.end ()) {
	    return it->second;
	}
	if (const auto it = this->m_combos.find (name); it != this->m_combos.end ()) {
	    return it->second;
	}
	return 0;
    };
    const int points = count ("LIGHTS_POINT");
    const int spots = count ("LIGHTS_SPOT");
    const int tubes = count ("LIGHTS_TUBE");
    const int directionals = count ("LIGHTS_DIRECTIONAL");
    // slot + 1 of the directional light CScene::renderShadows draws the shadow map of, 0 = none
    const int shadowed = count ("LIGHTS_DIRECTIONAL_SHADOWED");

    std::ostringstream out;
    out << "// begin of generated module LightingV1\n";
    if (points > 0) {
	out << "uniform vec4 g_LPoint_Color[" << points << "];\n"
	    << "uniform vec4 g_LPoint_Origin[" << points << "];\n";
    }
    if (spots > 0) {
	out << "uniform vec4 g_LSpot_Color[" << spots << "];\n"
	    << "uniform vec4 g_LSpot_Origin[" << spots << "];\n"
	    << "uniform vec4 g_LSpot_Direction[" << spots << "];\n"
	    << "uniform vec4 g_LSpot_Exponent[" << spots << "];\n";
    }
    if (tubes > 0) {
	out << "uniform vec4 g_LTube_Color[" << tubes << "];\n"
	    << "uniform vec4 g_LTube_OriginA[" << tubes << "];\n"
	    << "uniform vec4 g_LTube_OriginB[" << tubes << "];\n";
    }
    if (directionals > 0) {
	out << "uniform vec4 g_LDirectional_Color[" << directionals << "];\n"
	    << "uniform vec4 g_LDirectional_Direction[" << directionals << "];\n";
    }
    if (shadowed > 0) {
	// WE's rule: the first cascade whose box holds the point, lit outside the last one, which fades out at its
	// edge; nine taps one texel apart (common_pbr_2.h, PerformFixedShadowMapping)
	out << "uniform sampler2DArrayShadow g_ShadowMap;\n"
	    << "uniform mat4 g_ShadowMatrix0;\nuniform mat4 g_ShadowMatrix1;\nuniform mat4 g_ShadowMatrix2;\n"
	    << "float ShadowFactor_V1(vec3 worldPos)\n{\n"
	    << "\tvec4 world = vec4(worldPos, 1.0);\n"
	    << "\tvec3 p = (g_ShadowMatrix0 * world).xyz;\n\tfloat layer = 0.0;\n"
	    << "\tif (max(abs(p.x), abs(p.y)) >= 0.99 || abs(p.z) >= 0.99) { p = (g_ShadowMatrix1 * world).xyz; layer = 1.0; }\n"
	    << "\tif (max(abs(p.x), abs(p.y)) >= 0.99 || abs(p.z) >= 0.99) { p = (g_ShadowMatrix2 * world).xyz; layer = 2.0; }\n"
	    << "\tfloat edge = max(abs(p.x), abs(p.y));\n"
	    << "\tif (edge >= 0.99 || abs(p.z) >= 0.99) return 1.0;\n"
	    << "\tvec3 uv = p * 0.5 + vec3(0.5, 0.5, 0.5);\n"
	    << "\tfloat texel = 1.0 / " << SHADOW_MAP_SIZE << ".0;\n\tfloat lit = 0.0;\n"
	    << "\tfor (int y = -1; y <= 1; y++)\n\t\tfor (int x = -1; x <= 1; x++)\n"
	    << "\t\t\tlit += texture(g_ShadowMap, vec4(uv.xy + vec2(float(x), float(y)) * texel, layer, uv.z));\n"
	    << "\tlit /= 9.0;\n"
	    << "\treturn layer > 1.5 ? mix(lit, 1.0, smoothstep(0.89, 0.99, edge)) : lit;\n}\n";
    }
    out << "vec3 PerformLighting_V1(vec3 worldPos, vec3 color, vec3 normal, vec3 viewVector, vec3 specularTint, "
	   "vec3 ambient, float roughness, float metallic)\n{\n"
	<< "\tvec3 light = CAST3(0.0);\n";
    for (int i = 0; i < points; i++) {
	out << "\t{\n\tconst uint i = " << i << "u;\n"
	    << "\tvec3 lightDelta = g_LPoint_Origin[i].xyz - worldPos;\n"
	    << "\tlight += ComputePBRLightShadow(normal, lightDelta, viewVector, color, g_LPoint_Color[i].rgb, "
	       "g_LPoint_Color[i].w, g_LPoint_Origin[i].w, specularTint, ambient, roughness, metallic, 1.0);\n\t}\n";
    }
    for (int i = 0; i < spots; i++) {
	out << "\t{\n\tconst uint i = " << i << "u;\n"
	    << "\tvec3 lightDelta = g_LSpot_Origin[i].xyz - worldPos;\n"
	    << "\tfloat spotCookie = -dot(normalize(lightDelta), g_LSpot_Direction[i].xyz);\n"
	    << "\tspotCookie = smoothstep(g_LSpot_Direction[i].w, g_LSpot_Origin[i].w, spotCookie);\n"
	    << "\tlight += ComputePBRLightShadow(normal, lightDelta, viewVector, color, g_LSpot_Color[i].rgb * "
	       "spotCookie, g_LSpot_Color[i].w, g_LSpot_Exponent[i].x, specularTint, ambient, roughness, metallic, "
	       "1.0);\n\t}\n";
    }
    for (int i = 0; i < tubes; i++) {
	out << "\t{\n\tconst uint i = " << i << "u;\n"
	    << "\tvec3 lightDelta = PointSegmentDelta(worldPos, g_LTube_OriginA[i].xyz, g_LTube_OriginB[i].xyz);\n"
	    << "\tlight += ComputePBRLightShadow(normal, lightDelta, viewVector, color, g_LTube_Color[i].rgb, "
	       "g_LTube_Color[i].w, g_LTube_OriginA[i].w, specularTint, ambient, roughness, metallic, 1.0);\n\t}\n";
    }
    for (int i = 0; i < directionals; i++) {
	out << "\t{\n\tconst uint i = " << i << "u;\n"
	    << "\tlight += ComputePBRLightShadowInfinite(normal, g_LDirectional_Direction[i].xyz, viewVector, color, "
	       "g_LDirectional_Color[i].rgb, specularTint, ambient, roughness, metallic, "
	    << (i + 1 == shadowed ? "ShadowFactor_V1(worldPos)" : "1.0") << ");\n\t}\n";
    }
    out << "\treturn light;\n}\n// end of generated module LightingV1\n";
    return out.str ();
}

std::string ShaderUnit::applyLinkedVaryingCompatibility (std::string source) const {
    if (this->m_type != GLSLContext::UnitType_Vertex || this->m_link == nullptr) {
	return source;
    }

    std::regex fragmentVec4Varying (R"(\bvarying\s+vec4\s+([A-Za-z_][A-Za-z0-9_]*)\s*;)");
    std::smatch varyingMatch;
    std::string linked = this->m_link->m_preprocessed;
    size_t linkedOffset = 0;

    while (std::regex_search (linked.cbegin () + linkedOffset, linked.cend (), varyingMatch, fragmentVec4Varying)) {
	const std::string name = varyingMatch[1].str ();
	linkedOffset += varyingMatch.position () + varyingMatch.length ();

	const std::regex vertexVec2Decl ("\\bvarying\\s+vec2\\s+" + name + "\\s*;");
	if (!std::regex_search (source, vertexVec2Decl)) {
	    continue;
	}

	source = std::regex_replace (source, vertexVec2Decl, "varying vec4 " + name + ";");

	const std::regex assignment ("(^|\\n)([ \\t]*)" + name + "\\s*=\\s*([^;\\n]+);");
	std::smatch assignmentMatch;
	size_t offset = 0;
	while (std::regex_search (source.cbegin () + offset, source.cend (), assignmentMatch, assignment)) {
	    const std::string prefix = assignmentMatch[1].str ();
	    const std::string indent = assignmentMatch[2].str ();
	    const std::string expression = assignmentMatch[3].str ();
	    const std::string replacement = prefix + indent + name + " = vec4(" + expression + ", 0.0, 1.0);";
	    const size_t position = offset + assignmentMatch.position ();
	    source.replace (position, assignmentMatch.length (), replacement);
	    offset = position + replacement.length ();
	}
    }

    return source;
}

std::string ShaderUnit::applyFragmentTexCoordCompatibility (std::string source) const {
    if (this->m_type != GLSLContext::UnitType_Fragment) {
	return source;
    }

    const std::regex texCoordBeforeCast2 (R"(\bv_TexCoord\b(\s*[-+*/]\s*CAST2\s*\())");
    const std::regex cast2BeforeTexCoord (R"((CAST2\s*\([^)]+\)\s*[-+*/]\s*)\bv_TexCoord\b)");

    const std::regex wideTexCoordDecl (R"(\bvarying\s+vec[34]\s+v_TexCoord\s*;)");
    if (!std::regex_search (source, wideTexCoordDecl)
	|| (!std::regex_search (source, texCoordBeforeCast2) && !std::regex_search (source, cast2BeforeTexCoord))) {
	return source;
    }

    const std::string original = source;
    source = std::regex_replace (source, texCoordBeforeCast2, "v_TexCoord.xy$1");
    source = std::regex_replace (source, cast2BeforeTexCoord, "$1v_TexCoord.xy");

    if (source != original) {
	sLog.out ("Applied fragment TexCoord vec2 compatibility in ", this->m_file);
    }

    return source;
}

void ShaderUnit::parseComboConfiguration (const std::string& content, const int defaultValue) {
    // TODO: SUPPORT REQUIRES SO WE PROPERLY FOLLOW THE REQUIRED CHAIN
    JSON data;
    try {
	data = JSON::parse (content);
    } catch (const std::exception& e) {
	// workshop shaders ship hand-broken lines ("options":{Color":0,...) that WE still takes: keep the two
	// fields that matter here, the combo's name and its default
	static const std::regex nameRe (R"re("combo"\s*:\s*"([^"]+)")re");
	static const std::regex defaultRe (R"re("default"\s*:\s*(-?\d+)\s*[,}])re");
	std::smatch name;

	if (!std::regex_search (content, name, nameRe)) {
	    sLog.error ("Cannot parse combo metadata in shader ", this->m_file, ": ", e.what ());
	    return;
	}

	data = JSON::object ();
	data["combo"] = name[1].str ();

	if (std::smatch def; std::regex_search (content, def, defaultRe)) {
	    data["default"] = std::stoi (def[1].str ());
	}

	sLog.out ("Malformed combo metadata for ", name[1].str (), " in shader ", this->m_file, ", name and default kept");
    }
    const auto combo = data.require<std::string> ("combo", "cannot parse combo information");
    // ignore type as it seems to be used only on the editor
    // const auto type = data.find ("type");
    const auto defvalue = data.find ("default");

    // check the combos
    const auto entry = this->m_combos.find (combo);
    const auto entryOverride = this->m_overrideCombos.find (combo);

    // add the combo to the found list
    this->m_usedCombos.emplace (combo, true);

    // if the combo was not found in the predefined values this means that the default value in the JSON data can be
    // used so only define the ones that are not already defined
    if (entry == this->m_combos.end () && entryOverride == this->m_overrideCombos.end ()) {
	// if no combo is defined just load the default settings
	if (defvalue == data.end ()) {
	    // TODO: PROPERLY SUPPORT EMPTY COMBOS
	    this->m_discoveredCombos.emplace (combo, defaultValue);
	} else if (defvalue->is_number_float ()) {
	    sLog.exception ("float combos are not supported in shader ", this->m_file, ". ", combo);
	} else if (defvalue->is_number_integer ()) {
	    this->m_discoveredCombos.emplace (combo, defvalue->get<int> ());
	} else if (defvalue->is_string ()) {
	    sLog.exception ("string combos are not supported in shader ", this->m_file, ". ", combo);
	} else {
	    sLog.exception ("cannot parse combo information ", combo, ". unknown type for ", defvalue->dump ());
	}
    }
}

void ShaderUnit::parseParameterConfiguration (
    const std::string& type, const std::string& name, const std::string& content
) {
    JSON data;
    try {
	data = JSON::parse (content);
    } catch (const std::exception& e) {
	// like the combos above: 2530355779's hue shift speed has "range":[0,01], WE takes it, and without its
	// material name the speed stayed 0 and the colours froze. Keep the plain fields
	static const std::regex fieldRe (R"re("(material|default|combo|mode|label)"\s*:\s*(?:"([^"]*)"|(-?[\d.]+)\s*[,}]))re");

	data = JSON::object ();

	for (std::sregex_iterator it (content.begin (), content.end (), fieldRe), end; it != end; ++it) {
	    const auto& field = *it;

	    if (data.contains (field[1].str ())) {
		continue;
	    }

	    if (field[3].matched) {
		data[field[1].str ()] = std::strtod (field[3].str ().c_str (), nullptr);
	    } else {
		data[field[1].str ()] = field[2].str ();
	    }
	}

	if (!data.contains ("material") && !data.contains ("default")) {
	    sLog.error ("Cannot parse parameter metadata for ", name, " in shader ", this->m_file, ": ", e.what ());
	    return;
	}

	sLog.out ("Malformed parameter metadata for ", name, " in shader ", this->m_file, ", plain fields kept");
    }
    const auto material = data.optional ("material");
    const auto defvalue = data.optional ("default");
    // auto range = data.find ("range");
    const auto combo = data.find ("combo");

    // this is not a real parameter
    auto constant = this->m_constants.end ();

    if (material.has_value ()) {
	constant = this->m_constants.find (*material);
    }

    if (constant == this->m_constants.end () && !defvalue.has_value ()) {
	if (type != "sampler2D") {
	    sLog.exception ("Cannot parse parameter data for ", name, " in shader ", this->m_file);
	}
    }

    Variables::ShaderVariable* parameter = nullptr;

    // a vector's default can be a plain number: 3370055069's "pos" is a vec2 with 0, and the layer failed to load
    const auto vectorDefault = [&defvalue] {
	return defvalue->is_string () ? defvalue->get<std::string> () : defvalue->dump ();
    };

    if (type == "vec4") {
	parameter = new Variables::ShaderVariableVector4 (VectorBuilder::parse<glm::vec4> (vectorDefault ()));
    } else if (type == "vec3") {
	parameter = new Variables::ShaderVariableVector3 (VectorBuilder::parse<glm::vec3> (vectorDefault ()));
    } else if (type == "vec2") {
	parameter = new Variables::ShaderVariableVector2 (VectorBuilder::parse<glm::vec2> (vectorDefault ()));
    } else if (type == "float") {
	if (defvalue->is_string ()) {
	    parameter = new Variables::ShaderVariableFloat (std::strtof (defvalue->get<std::string> ().c_str (), nullptr));
	} else {
	    parameter = new Variables::ShaderVariableFloat (defvalue->get<float> ());
	}
    } else if (type == "int") {
	if (defvalue->is_string ()) {
	    parameter = new Variables::ShaderVariableInteger (std::stoi (defvalue->get<std::string> ()));
	} else {
	    parameter = new Variables::ShaderVariableInteger (defvalue->get<int> ());
	}
    } else if (type == "sampler2D" || type == "sampler2DComparison") {
	// samplers can have special requirements, check what sampler we're working with and create definitions
	// if needed
	const auto textureName = data.find ("default");
	// TODO: CREATE TEXTURE WITH THE GIVEN COLOR
	// extract the texture number from the name
	const char value = name.at (std::string ("g_Texture").length ());
	const auto requireany = data.find ("requireany");
	const auto require = data.find ("require");
	// now convert it to integer
	// TODO: BETTER CONVERSION HERE
	size_t index = value - '0';
	// TODO: SUPPORT USER TEXTURES!!

	if (combo != data.end ()) {
	    // TODO: CLEANUP HOW THIS IS DETERMINED FIRST
	    // if the texture exists (and is not null), add to the combo
	    const auto textureSlotUsed
		= this->m_passTextures.contains (index) || this->m_overrideTextures.contains (index);
	    bool isRequired = false;
	    int comboValue = 1;

	    if (textureSlotUsed) {
		// nothing extra to do, the texture exists, the combo must be set
		// these tend to not have default value
		isRequired = true;
	    } else if (require != data.end ()) {
		// this is required based on certain conditions
		if (requireany != data.end () && requireany->get<bool> ()) {
		    // any of the values set are valid, check for them
		    for (const auto& item : require->items ()) {
			const std::string& macro = item.key ();
			const auto it = this->m_combos.find (macro);

			// if any of the values matched, this option is required
			if (it == this->m_combos.end () || this->m_overrideCombos.contains (macro)
			    || it->second != item.value ()) {
			    isRequired = true;
			    break;
			}
		    }
		} else {
		    isRequired = true;

		    // all values must match for it to be required
		    for (const auto& item : require->items ()) {
			const std::string& macro = item.key ();
			const auto it = this->m_combos.find (macro);

			// these can not exist and that'd be fine, we just care about the values
			if ((it != this->m_combos.end () || this->m_overrideCombos.contains (macro))
			    && it->second == item.value ()) {
			    isRequired = false;
			    break;
			}
		    }
		}
	    }

	    if (isRequired && !textureSlotUsed) {
		if (!defvalue.has_value ()) {
		    isRequired = false;
		} else {
		    // is the combo registered already?
		    // if not, add it with the default value
		    // there's already a combo providing this value, so it doesn't need to be added
		    if (this->m_combos.contains (*combo) || this->m_overrideCombos.contains (*combo)) {
			isRequired = false;
			// otherwise a default value must be used
		    } else if (defvalue->is_string ()) {
			comboValue = std::stoi (defvalue->get<std::string> ().c_str ());
		    } else if (defvalue->is_number ()) {
			comboValue = *defvalue;
		    } else {
			sLog.exception (
			    "Cannot determine default value for combo ", combo->get<std::string> (),
			    " because it's not specified by the shader and is not given a default value: ", this->m_file
			);
		    }
		}
	    }

	    if (isRequired) {
		// add the new combo to the list
		this->m_discoveredCombos.emplace (*combo, comboValue);
		// textures linked to combos need to be tracked too
		this->m_usedCombos.emplace (*combo, true);
	    }

	    // a packed mask (genericimage4's PBRMASKS: metallic, roughness, reflection, emissive in r/g/b/a)
	    // turns on the combos of the components its .tex flags name (bit 20 = the first one) and no others,
	    // as WE does (FUN_14016c800): a white mask without flags must not make 3589454154's planet glow
	    const auto components = data.find ("components");

	    const auto present = this->m_combos.find ("TEX" + std::to_string (index) + "COMPONENTS");

	    if (textureSlotUsed && components != data.end () && components->is_array ()
		&& present != this->m_combos.end ()) {
		int bit = 0;
		for (const auto& component : *components) {
		    const bool on = ((present->second >> bit) & 1) != 0;
		    bit++;
		    if (on && component.contains ("combo")) {
			const std::string componentCombo = component["combo"].get<std::string> ();
			this->m_discoveredCombos.emplace (componentCombo, 1);
			this->m_usedCombos.emplace (componentCombo, true);
		    }
		}
	    }
	}

	if (textureName != data.end ()) {
	    this->m_defaultTextures.emplace (index, *textureName);
	}

	// samplers are not saved, we can ignore them for now
	return;
    } else {
	sLog.error ("Unknown parameter type: ", type, " for ", name, " in shader ", this->m_file);
	return;
    }

    if (material.has_value () && parameter != nullptr) {
	parameter->setIdentifierName (*material);
	parameter->setName (name);

	this->m_parameters.push_back (parameter);
    }
}

const ComboMap& ShaderUnit::getCombos () const { return this->m_combos; }

const ComboMap& ShaderUnit::getDiscoveredCombos () const { return this->m_discoveredCombos; }

void ShaderUnit::linkToUnit (const ShaderUnit* unit) { this->m_link = unit; }

const ShaderUnit* ShaderUnit::getLinkedUnit () const { return this->m_link; }

const std::string& ShaderUnit::compile () {
    if (!this->m_final.empty ()) {
	return this->m_final;
    }

    this->m_final = SHADER_HEADER (this->m_file);

    if (this->m_type == GLSLContext::UnitType_Fragment) {
	this->m_final += FRAGMENT_SHADER_DEFINES;
    } else {
	this->m_final += VERTEX_SHADER_DEFINES;
    }

    std::map<std::string, bool> addedCombos;

    for (const auto& [name, value] : this->m_overrideCombos) {
	std::string uppercase;
	std::ranges::transform (name, std::back_inserter (uppercase), ::toupper);

	if (!addedCombos.contains (uppercase)) {
	    this->m_final += DEFINE_COMBO (uppercase, value);
	    addedCombos.emplace (uppercase, true);
	}
    }

    // now add all the combos to the source
    for (const auto& [name, value] : this->m_combos) {
	std::string uppercase;
	std::ranges::transform (name, std::back_inserter (uppercase), ::toupper);

	if (!addedCombos.contains (uppercase)) {
	    this->m_final += DEFINE_COMBO (uppercase, value);
	    addedCombos.emplace (uppercase, true);
	}
    }

    for (const auto& [name, value] : this->m_discoveredCombos) {
	std::string uppercase;
	std::ranges::transform (name, std::back_inserter (uppercase), ::toupper);

	if (!addedCombos.contains (uppercase)) {
	    this->m_final += DEFINE_COMBO (uppercase, value);
	    addedCombos.emplace (uppercase, true);
	}
    }

    if (this->m_link != nullptr) {
	for (const auto& [name, value] : this->m_link->getCombos ()) {
	    std::string uppercase;
	    std::ranges::transform (name, std::back_inserter (uppercase), ::toupper);

	    if (!addedCombos.contains (uppercase)) {
		this->m_final += DEFINE_COMBO (uppercase, value);
		addedCombos.emplace (uppercase, true);
	    }
	}

	for (const auto& [name, value] : this->m_link->getDiscoveredCombos ()) {
	    std::string uppercase;
	    std::ranges::transform (name, std::back_inserter (uppercase), ::toupper);

	    if (!addedCombos.contains (uppercase)) {
		this->m_final += DEFINE_COMBO (uppercase, value);
		addedCombos.emplace (uppercase, true);
	    }
	}
    }

    // this should be the rest of the shader
    this->m_final
	+= this->applyFragmentTexCoordCompatibility (this->applyLinkedVaryingCompatibility (this->m_preprocessed));

    // the pass itself handles shader compilation, the unit doesn't have enough information for this step
    return this->m_final;
}

const std::vector<Variables::ShaderVariable*>& ShaderUnit::getParameters () const { return this->m_parameters; }
const TextureMap& ShaderUnit::getTextures () const { return this->m_defaultTextures; }
