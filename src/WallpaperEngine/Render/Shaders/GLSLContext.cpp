#include <cstdlib>
#include <fstream>
#include <algorithm>
#include <map>
#include <regex>
#include "GLSLContext.h"
#include "WallpaperEngine/Logging/Log.h"

#include <cassert>
#include <memory>

#include "SPIRV/GlslangToSpv.h"
#include "glslang/Include/ResourceLimits.h"
#include "glslang/Public/ShaderLang.h"
#include "spirv_glsl.hpp"

using namespace WallpaperEngine::Render::Shaders;

TBuiltInResource BuiltInResource = { .maxLights = 32,
				     .maxClipPlanes = 6,
				     .maxTextureUnits = 32,
				     .maxTextureCoords = 32,
				     .maxVertexAttribs = 64,
				     .maxVertexUniformComponents = 4096,
				     .maxVaryingFloats = 64,
				     .maxVertexTextureImageUnits = 32,
				     .maxCombinedTextureImageUnits = 80,
				     .maxTextureImageUnits = 32,
				     .maxFragmentUniformComponents = 4096,
				     .maxDrawBuffers = 32,
				     .maxVertexUniformVectors = 128,
				     .maxVaryingVectors = 8,
				     .maxFragmentUniformVectors = 16,
				     .maxVertexOutputVectors = 16,
				     .maxFragmentInputVectors = 15,
				     .minProgramTexelOffset = -8,
				     .maxProgramTexelOffset = 7,
				     .maxClipDistances = 8,
				     .maxComputeWorkGroupCountX = 65535,
				     .maxComputeWorkGroupCountY = 65535,
				     .maxComputeWorkGroupCountZ = 65535,
				     .maxComputeWorkGroupSizeX = 1024,
				     .maxComputeWorkGroupSizeY = 1024,
				     .maxComputeWorkGroupSizeZ = 64,
				     .maxComputeUniformComponents = 1024,
				     .maxComputeTextureImageUnits = 16,
				     .maxComputeImageUniforms = 8,
				     .maxComputeAtomicCounters = 8,
				     .maxComputeAtomicCounterBuffers = 1,
				     .maxVaryingComponents = 60,
				     .maxVertexOutputComponents = 64,
				     .maxGeometryInputComponents = 64,
				     .maxGeometryOutputComponents = 128,
				     .maxFragmentInputComponents = 128,
				     .maxImageUnits = 8,
				     .maxCombinedImageUnitsAndFragmentOutputs = 8,
				     .maxCombinedShaderOutputResources = 8,
				     .maxImageSamples = 0,
				     .maxVertexImageUniforms = 0,
				     .maxTessControlImageUniforms = 0,
				     .maxTessEvaluationImageUniforms = 0,
				     .maxGeometryImageUniforms = 0,
				     .maxFragmentImageUniforms = 8,
				     .maxCombinedImageUniforms = 8,
				     .maxGeometryTextureImageUnits = 16,
				     .maxGeometryOutputVertices = 256,
				     .maxGeometryTotalOutputComponents = 1024,
				     .maxGeometryUniformComponents = 1024,
				     .maxGeometryVaryingComponents = 64,
				     .maxTessControlInputComponents = 128,
				     .maxTessControlOutputComponents = 128,
				     .maxTessControlTextureImageUnits = 16,
				     .maxTessControlUniformComponents = 1024,
				     .maxTessControlTotalOutputComponents = 4096,
				     .maxTessEvaluationInputComponents = 128,
				     .maxTessEvaluationOutputComponents = 128,
				     .maxTessEvaluationTextureImageUnits = 16,
				     .maxTessEvaluationUniformComponents = 1024,
				     .maxTessPatchComponents = 120,
				     .maxPatchVertices = 32,
				     .maxTessGenLevel = 64,
				     .maxViewports = 16,
				     .maxVertexAtomicCounters = 0,
				     .maxTessControlAtomicCounters = 0,
				     .maxTessEvaluationAtomicCounters = 0,
				     .maxGeometryAtomicCounters = 0,
				     .maxFragmentAtomicCounters = 8,
				     .maxCombinedAtomicCounters = 8,
				     .maxAtomicCounterBindings = 1,
				     .maxVertexAtomicCounterBuffers = 0,
				     .maxTessControlAtomicCounterBuffers = 0,
				     .maxTessEvaluationAtomicCounterBuffers = 0,
				     .maxGeometryAtomicCounterBuffers = 0,
				     .maxFragmentAtomicCounterBuffers = 1,
				     .maxCombinedAtomicCounterBuffers = 1,
				     .maxAtomicCounterBufferSize = 16384,
				     .maxTransformFeedbackBuffers = 4,
				     .maxTransformFeedbackInterleavedComponents = 64,
				     .maxCullDistances = 8,
				     .maxCombinedClipAndCullDistances = 8,
				     .maxSamples = 4,
				     .maxMeshOutputVerticesNV = 256,
				     .maxMeshOutputPrimitivesNV = 512,
				     .maxMeshWorkGroupSizeX_NV = 32,
				     .maxMeshWorkGroupSizeY_NV = 1,
				     .maxMeshWorkGroupSizeZ_NV = 1,
				     .maxTaskWorkGroupSizeX_NV = 32,
				     .maxTaskWorkGroupSizeY_NV = 1,
				     .maxTaskWorkGroupSizeZ_NV = 1,
				     .maxMeshViewCountNV = 4,
				     .limits = {
					 .nonInductiveForLoops = true,
					 .whileLoops = true,
					 .doWhileLoops = true,
					 .generalUniformIndexing = true,
					 .generalAttributeMatrixVectorIndexing = true,
					 .generalVaryingIndexing = true,
					 .generalSamplerIndexing = true,
					 .generalVariableIndexing = true,
					 .generalConstantMatrixVectorIndexing = true,
				     } };

GLSLContext::GLSLContext () {
    assert (this->sInstance == nullptr);

    glslang::InitializeProcess ();
}

GLSLContext::~GLSLContext () { glslang::FinalizeProcess (); }

GLSLContext& GLSLContext::get () {
    if (sInstance == nullptr) {
	sInstance = std::make_unique<GLSLContext> ();
    }

    return *sInstance;
}

namespace {
/**
 * Drops each #endif that closes nothing. WE compiles such shaders (3082978660's Simple Audio Bars, both audio
 * bars of 3326873240, has one after its DEFORMITY blocks) and glslang refuses them, which left those objects
 * undrawn. A stray #endif is an error anywhere else, so this cannot change a shader that compiled before
 */
std::string dropUnmatchedEndifs (const std::string& source) {
    std::string out;
    out.reserve (source.size ());
    int depth = 0;
    size_t start = 0;

    while (start < source.size ()) {
	size_t end = source.find ('\n', start);
	end = end == std::string::npos ? source.size () : end + 1;
	const std::string line = source.substr (start, end - start);
	const size_t first = line.find_first_not_of (" \t");
	bool keep = true;

	if (first != std::string::npos && line[first] == '#') {
	    const size_t word = line.find_first_not_of (" \t", first + 1);
	    const std::string directive = word == std::string::npos ? "" : line.substr (word, 6);

	    if (directive.rfind ("if", 0) == 0) {
		depth++;
	    } else if (directive.rfind ("endif", 0) == 0) {
		keep = depth > 0;
		depth = std::max (0, depth - 1);
	    }
	}

	if (keep) {
	    out += line;
	}

	start = end;
    }

    return out;
}

/**
 * HLSL lets a pixel shader write to its inputs; GLSL does not (3082978660's modified audio bars write
 * v_TexCoord). For each varying the fragment shader assigns, the varying is renamed in both stages and the
 * fragment gets a writable global of the old name, copied from it first thing in main. A shader can have one
 * main per #if branch (3232289987's auto_sway has three), so each gets the copy, if its branch declares the
 * varying. Shaders that never write a varying are returned as they are
 */
void copyAssignedVaryings (std::string& vertex, std::string& fragment) {
    static const std::regex declaration (R"(\bvarying\s+(\w+)\s+(\w+)\s*;)");

    for (auto it = std::sregex_iterator (fragment.begin (), fragment.end (), declaration);
	 it != std::sregex_iterator (); ++it) {
	const std::string type = (*it)[1];
	const std::string name = (*it)[2];
	const std::regex assigned ("\\b" + name + R"((\.\w+|\[[^\]]*\])?\s*([-+*/]?=)(?!=))");

	if (!std::regex_search (fragment, assigned)) {
	    continue;
	}

	const std::string renamed = name + "_weIn";
	const std::regex word ("\\b" + name + "\\b");
	vertex = std::regex_replace (vertex, word, renamed);
	fragment = std::regex_replace (
	    fragment, std::regex (R"(\bvarying\s+)" + type + R"(\s+)" + name + R"(\s*;)"),
	    "varying " + type + " " + renamed + ";\n" + type + " " + name + ";\n#define WE_COPY_" + name + " 1\n"
	);
	fragment = std::regex_replace (
	    fragment, std::regex (R"(\bvoid\s+main\s*\(\s*(void)?\s*\)\s*\{)"),
	    "void main () {\n#ifdef WE_COPY_" + name + "\n\t" + name + " = " + renamed + ";\n#endif\n"
	);
	// the search above restarted on a changed string
	copyAssignedVaryings (vertex, fragment);
	return;
    }
}

/**
 * The same for the vertex shader's inputs (3450697231's shadow effect scales a_TexCoord in place, and both texts
 * with it were dropped). The attribute keeps its name, the buffers are bound by it; the code gets the copy
 */
void copyAssignedAttributes (std::string& vertex) {
    static const std::regex declaration (R"(\battribute\s+(\w+)\s+(\w+)\s*;)");
    static const std::regex main (R"(\bvoid\s+main\s*\(\s*(void)?\s*\)\s*\{)");
    std::map<std::string, std::string> assigned;

    for (auto it = std::sregex_iterator (vertex.begin (), vertex.end (), declaration);
	 it != std::sregex_iterator (); ++it) {
	const std::string name = (*it)[2];

	if (std::regex_search (
		vertex, std::regex ("\\b" + name + R"((\.\w+|\[[^\]]*\])?\s*([-+*/]?=)(?!=))")
	    )) {
	    assigned.emplace (name, (*it)[1]);
	}
    }

    for (const auto& [name, type] : assigned) {
	const std::string copy = name + "_weCopy";
	const std::string declared = "attribute " + type + " " + name + ";";
	vertex = std::regex_replace (vertex, std::regex ("\\b" + name + "\\b"), copy);
	vertex = std::regex_replace (
	    vertex, std::regex (R"(\battribute\s+\w+\s+)" + copy + R"(\s*;)"), declared + "\n" + type + " " + copy + ";"
	);
	vertex = std::regex_replace (vertex, main, "void main () {\n\t" + copy + " = " + name + ";");
    }
}
} // namespace

// WPE_SHADER_DUMP=<dir>: write the source of a shader glslang or the GL driver rejects, to find the failing line
void GLSLContext::dumpFailedShader (const char* stage, const std::string& source) {
    const char* dir = std::getenv ("WPE_SHADER_DUMP");
    if (dir == nullptr)
	return;
    static int count = 0;
    std::ofstream out (std::string (dir) + "/" + stage + "-" + std::to_string (count++) + ".glsl");
    out << source;
}

std::pair<std::string, std::string> GLSLContext::toGlsl (const std::string& vertexIn, const std::string& fragmentIn) {
    std::string vertex = dropUnmatchedEndifs (vertexIn);
    std::string fragment = dropUnmatchedEndifs (fragmentIn);
    copyAssignedVaryings (vertex, fragment);
    copyAssignedAttributes (vertex);

    if (this->m_overlayBackdrop.has_value ()) {
	// the fragment colour is out_FragColor by now (ShaderUnit renames gl_FragColor)
	static const std::regex blend (
	    R"((\w*FragColor)\.rgb\s*=\s*ApplyBlending\s*\(\s*BLENDMODE\s*,\s*screen\.rgb\s*,\s*\1\.rgb\s*,\s*)"
	    R"(\1\.a\s*\)\s*;\s*\1\.a\s*=\s*screen\.a\s*;)"
	);
	const std::string backdrop = std::to_string (this->m_overlayBackdrop.value ());
	fragment = std::regex_replace (
	    fragment, blend,
	    "{ float overlayA = $1.a; vec3 overlayL = vec3(" + backdrop
		+ "); vec3 overlayO = ApplyBlending(BLENDMODE, overlayL, $1.rgb, overlayA); "
		  "$1.rgb = overlayA > 0.0 ? max(overlayO - overlayL * (1.0 - overlayA), vec3(0.0)) / overlayA "
		  ": vec3(0.0); $1.a = overlayA; }"
	);
    }
    glslang::TShader vertexShader (EShLangVertex);

    const char* vertexSource = vertex.c_str ();
    vertexShader.setStrings (&vertexSource, 1);
    vertexShader.setEntryPoint ("main");
    vertexShader.setEnvInput (glslang::EShSourceGlsl, EShLangVertex, glslang::EShClientOpenGL, 330);
    vertexShader.setEnvClient (glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
    vertexShader.setEnvTarget (glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
    vertexShader.setAutoMapLocations (true);
    vertexShader.setAutoMapBindings (true);

    if (!vertexShader.parse (&BuiltInResource, 100, false, EShMsgDefault)) {
	sLog.error ("GLSL vertex unit parsing Failed: ", vertexShader.getInfoLog ());
	dumpFailedShader ("vert", vertex);
	return { "", "" };
    }
    glslang::TShader fragmentShader (EShLangFragment);

    const char* fragmentSource = fragment.c_str ();
    fragmentShader.setStrings (&fragmentSource, 1);
    fragmentShader.setEntryPoint ("main");
    fragmentShader.setEnvInput (glslang::EShSourceGlsl, EShLangFragment, glslang::EShClientOpenGL, 330);
    fragmentShader.setEnvClient (glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
    fragmentShader.setEnvTarget (glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
    fragmentShader.setAutoMapLocations (true);
    fragmentShader.setAutoMapBindings (true);

    if (!fragmentShader.parse (&BuiltInResource, 100, false, EShMsgDefault)) {
	sLog.error ("GLSL fragment unit parsing Failed: ", fragmentShader.getInfoLog ());
	dumpFailedShader ("frag", fragment);
	return { "", "" };
    }
    glslang::TProgram program;
    program.addShader (&vertexShader);
    program.addShader (&fragmentShader);

    if (!program.link (EShMsgDefault)) {
	sLog.error ("Program Linking Failed: ", program.getInfoLog ());
	return { "", "" };
    }

    std::vector<uint32_t> spirv;
    glslang::GlslangToSpv (*program.getIntermediate (EShLangVertex), spirv);

    spirv_cross::CompilerGLSL vertexCompiler (spirv);
    spirv_cross::CompilerGLSL::Options options;
    options.version = 330;
    options.es = false;
    vertexCompiler.set_common_options (options);

    spirv.clear ();
    glslang::GlslangToSpv (*program.getIntermediate (EShLangFragment), spirv);

    spirv_cross::CompilerGLSL fragmentCompiler (spirv);
    options.version = 330;
    options.es = false;
    fragmentCompiler.set_common_options (options);

    return { vertexCompiler.compile () + "#if 0\n" + vertex + "\n#endif",
	     fragmentCompiler.compile () + "#if 0\n" + fragment + "\n#endif" };
}

std::unique_ptr<GLSLContext> GLSLContext::sInstance = nullptr;