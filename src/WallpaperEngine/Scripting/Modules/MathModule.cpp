#include "MathModule.h"

#include <algorithm>
#include <cmath>

#include "WallpaperEngine/Scripting/ScriptEngine.h"

using namespace WallpaperEngine::Scripting::Modules;

#define min_f(a, b, c) (fminf (a, fminf (b, c)))
#define max_f(a, b, c) (fmaxf (a, fmaxf (b, c)))

static uint32_t MathModuleInstanceId = 0;
std::map<uint32_t, MathModule&> mathModules;

int wemath_init (JSContext* ctx, JSModuleDef* m);

// WE's WEMath is plain JS (assets/scripts/jsmodules/wemath.js): no argument checks, so a missing or
// undefined argument gives NaN instead of a throw. The fork threw "bad call" on anything not a number
static double wemath_arg (JSContext* ctx, int argc, JSValueConst* argv, int i, bool& failed) {
    double v = NAN;
    if (i < argc && JS_ToFloat64 (ctx, &v, argv[i]) < 0) {
	failed = true;
    }
    return v;
}

// smoothStep (min, max, v): x = clamp ((v - min) / (max - min), 0, 1); x * x * (3 - 2 * x)
JSValue wemath_smoothstep (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) {
    bool failed = false;
    const double edge0 = wemath_arg (ctx, argc, argv, 0, failed);
    const double edge1 = wemath_arg (ctx, argc, argv, 1, failed);
    const double v = wemath_arg (ctx, argc, argv, 2, failed);
    if (failed) {
	return JS_EXCEPTION;
    }
    // Math.max (0, Math.min (1, NaN)) is NaN in JS, as fmax/fmin would not be
    double x = (v - edge0) / (edge1 - edge0);
    if (!std::isnan (x)) {
	x = std::max (0.0, std::min (1.0, x));
    }
    return JS_NewFloat64 (ctx, x * x * (3 - 2 * x));
}

// mix (a, b, v): a + (b - a) * v
JSValue wemath_mix (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) {
    bool failed = false;
    const double a = wemath_arg (ctx, argc, argv, 0, failed);
    const double b = wemath_arg (ctx, argc, argv, 1, failed);
    const double v = wemath_arg (ctx, argc, argv, 2, failed);
    if (failed) {
	return JS_EXCEPTION;
    }
    return JS_NewFloat64 (ctx, a + (b - a) * v);
}

MathModule::MathModule (ScriptEngine& engine) : ScriptModule (engine, "WEMath", wemath_init) {
    this->m_instanceId = ++MathModuleInstanceId;

    JS_AddModuleExport (this->getEngine ().getContext (), this->getDefinition (), "smoothStep");
    JS_AddModuleExport (this->getEngine ().getContext (), this->getDefinition (), "mix");
    JS_AddModuleExport (this->getEngine ().getContext (), this->getDefinition (), "deg2rad");
    JS_AddModuleExport (this->getEngine ().getContext (), this->getDefinition (), "rad2deg");

    mathModules.emplace (this->m_instanceId, *this);
}

MathModule::~MathModule () { mathModules.erase (this->m_instanceId); }

// QuickJS wants a C module's export names declared when the module is created (JS_AddModuleExport) and their
// values set from its init function (JS_SetModuleExport), which runs when the module is first imported. Upstream had
// the two swapped: every set failed (no such export yet), so WEMath.* read undefined and each call threw
// "TypeError: not a function" (3263183365's day/night weights, every WEMath.mix fade script)
int wemath_init (JSContext* ctx, JSModuleDef* m) {
    uint32_t id = 0;

    for (const auto& [instanceId, module] : mathModules) {
	if (module.getDefinition () == m) {
	    id = instanceId;
	}
    }

    JS_SetModuleExport (
	ctx, m, "smoothStep",
	JS_NewCFunctionMagic (
	    ctx, wemath_smoothstep, "smoothStep", 3, JS_CFUNC_generic_magic,
	    id
	)
    );

    JS_SetModuleExport (
	ctx, m, "mix",
	JS_NewCFunctionMagic (
	    ctx, wemath_mix, "mix", 1, JS_CFUNC_generic_magic, id
	)
    );

    JS_SetModuleExport (
	ctx, m, "deg2rad",
	JS_NewFloat64 (ctx, 0.01745329251994329576923690768489)
    );

    JS_SetModuleExport (
	ctx, m, "rad2deg",
	JS_NewFloat64 (ctx, 57.295779513082320876798154814105)
    );

    return 0;
}
