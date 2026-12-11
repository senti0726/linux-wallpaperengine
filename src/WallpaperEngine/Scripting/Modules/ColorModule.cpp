#include "ColorModule.h"

#include "WallpaperEngine/Scripting/ScriptEngine.h"

using namespace WallpaperEngine::Scripting::Modules;

#include <algorithm>
#include <cmath>

static uint32_t ColorModuleInstanceId = 0;
std::map<uint32_t, ColorModule&> colorModules;

int wecolor_init (JSContext* ctx, JSModuleDef* m);

JSValue wecolor_rgb2hsv (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) {
    if (argc != 1) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    if (JS_VALUE_GET_TAG (argv[0]) != JS_TAG_OBJECT) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    JSValue x = JS_GetPropertyStr (ctx, argv[0], "x");
    JSValue y = JS_GetPropertyStr (ctx, argv[0], "y");
    JSValue z = JS_GetPropertyStr (ctx, argv[0], "z");

    double xVal = 0.0f, yVal = 0.0f, zVal = 0.0f;

    JS_ToFloat64 (ctx, &xVal, x);
    JS_ToFloat64 (ctx, &yVal, y);
    JS_ToFloat64 (ctx, &zVal, z);

    // WE's own assets/scripts/jsmodules/wecolor.js: hue is 0..1, not degrees. In degrees a script cycling
    // hsv2rgb ({x: Date.now () / 10000 % 10, ...}) moved 1/36 of the wheel per WE cycle (1888636115's rainbow
    // tint stood still on pink while WE went round once every 10 s)
    double h = 0.0, s, v;
    const double max = std::max ({xVal, yVal, zVal});
    const double min = std::min ({xVal, yVal, zVal});
    const double d = max - min;

    s = max == 0.0 ? 0.0 : d / max;
    v = max;

    if (max == min) {
	h = 0.0;
    } else if (max == xVal) {
	h = ((yVal - zVal) + d * (yVal < zVal ? 6.0 : 0.0)) / (6.0 * d);
    } else if (max == yVal) {
	h = ((zVal - xVal) + d * 2.0) / (6.0 * d);
    } else {
	h = ((xVal - yVal) + d * 4.0) / (6.0 * d);
    }

    const auto it = colorModules.find (magic);

    if (it == colorModules.end ()) {
	return JS_UNDEFINED;
    }

    JSValue value = it->second.getEngine ().getAdapters ().vec3->instantiate ();

    JS_SetPropertyStr (ctx, value, "x", JS_NewFloat64 (ctx, h));
    JS_SetPropertyStr (ctx, value, "y", JS_NewFloat64 (ctx, s));
    JS_SetPropertyStr (ctx, value, "z", JS_NewFloat64 (ctx, v));

    return value;
}

JSValue wecolor_hsv2rgb (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) {
    if (argc != 1) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    if (JS_VALUE_GET_TAG (argv[0]) != JS_TAG_OBJECT) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    JSValue x = JS_GetPropertyStr (ctx, argv[0], "x");
    JSValue y = JS_GetPropertyStr (ctx, argv[0], "y");
    JSValue z = JS_GetPropertyStr (ctx, argv[0], "z");

    double xVal = 0.0f, yVal = 0.0f, zVal = 0.0f;

    JS_ToFloat64 (ctx, &xVal, x);
    JS_ToFloat64 (ctx, &yVal, y);
    JS_ToFloat64 (ctx, &zVal, z);

    // WE's wecolor.js: hue 0..1, wrapping both ways (see rgb2hsv above)
    double r, g, b;

    const double i = std::floor (xVal * 6.0);
    const double f = xVal * 6.0 - i;
    const double p = zVal * (1.0 - yVal);
    const double q = zVal * (1.0 - f * yVal);
    const double t = zVal * (1.0 - (1.0 - f) * yVal);
    const int hi = ((static_cast<int> (std::fmod (i, 6.0)) % 6) + 6) % 6;

    switch (hi) {
	case 0:
	    r = zVal, g = t, b = p;
	    break;
	case 1:
	    r = q, g = zVal, b = p;
	    break;
	case 2:
	    r = p, g = zVal, b = t;
	    break;
	case 3:
	    r = p, g = q, b = zVal;
	    break;
	case 4:
	    r = t, g = p, b = zVal;
	    break;
	case 5:
	    r = zVal, g = p, b = q;
	    break;
	default:
	    r = 0, g = 0, b = 0;
	    break;
    }

    const auto it = colorModules.find (magic);

    if (it == colorModules.end ()) {
	return JS_UNDEFINED;
    }

    JSValue value = it->second.getEngine ().getAdapters ().vec3->instantiate ();

    JS_SetPropertyStr (ctx, value, "x", JS_NewFloat64 (ctx, r));
    JS_SetPropertyStr (ctx, value, "y", JS_NewFloat64 (ctx, g));
    JS_SetPropertyStr (ctx, value, "z", JS_NewFloat64 (ctx, b));

    return value;
}

JSValue wecolor_normalizecolor (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) {
    if (argc != 1) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    if (JS_VALUE_GET_TAG (argv[0]) != JS_TAG_OBJECT) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    const auto it = colorModules.find (magic);

    if (it == colorModules.end ()) {
	return JS_UNDEFINED;
    }

    JSValue x = JS_GetPropertyStr (ctx, argv[0], "x");
    JSValue y = JS_GetPropertyStr (ctx, argv[0], "y");
    JSValue z = JS_GetPropertyStr (ctx, argv[0], "z");

    if (!JS_IsNumber (x) || !JS_IsNumber (y) || !JS_IsNumber (z)) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    double xVal = 0.0f, yVal = 0.0f, zVal = 0.0f;

    JS_ToFloat64 (ctx, &xVal, x);
    JS_ToFloat64 (ctx, &yVal, y);
    JS_ToFloat64 (ctx, &zVal, z);

    JSValue value = it->second.getEngine ().getAdapters ().vec3->instantiate ();

    JS_SetPropertyStr (ctx, value, "x", JS_NewFloat64 (ctx, xVal / 255.0f));
    JS_SetPropertyStr (ctx, value, "y", JS_NewFloat64 (ctx, yVal / 255.0f));
    JS_SetPropertyStr (ctx, value, "z", JS_NewFloat64 (ctx, zVal / 255.0f));

    return value;
}

JSValue wecolor_expandcolor (JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) {
    if (argc != 1) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    if (JS_VALUE_GET_TAG (argv[0]) != JS_TAG_OBJECT) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    const auto it = colorModules.find (magic);

    if (it == colorModules.end ()) {
	return JS_UNDEFINED;
    }

    JSValue x = JS_GetPropertyStr (ctx, argv[0], "x");
    JSValue y = JS_GetPropertyStr (ctx, argv[0], "y");
    JSValue z = JS_GetPropertyStr (ctx, argv[0], "z");

    if (!JS_IsNumber (x) || !JS_IsNumber (y) || !JS_IsNumber (z)) {
	return JS_ThrowTypeError (ctx, "%s: bad call (fork)", __func__);
    }

    double xVal = 0.0f, yVal = 0.0f, zVal = 0.0f;

    JS_ToFloat64 (ctx, &xVal, x);
    JS_ToFloat64 (ctx, &yVal, y);
    JS_ToFloat64 (ctx, &zVal, z);

    JSValue value = it->second.getEngine ().getAdapters ().vec3->instantiate ();

    JS_SetPropertyStr (ctx, value, "x", JS_NewFloat64 (ctx, xVal * 255.0f));
    JS_SetPropertyStr (ctx, value, "y", JS_NewFloat64 (ctx, yVal * 255.0f));
    JS_SetPropertyStr (ctx, value, "z", JS_NewFloat64 (ctx, zVal * 255.0f));

    return value;
}

ColorModule::ColorModule (ScriptEngine& engine) : ScriptModule (engine, "WEColor", wecolor_init) {
    this->m_instanceId = ++ColorModuleInstanceId;

    JS_AddModuleExport (this->getEngine ().getContext (), this->getDefinition (), "rgb2hsv");
    JS_AddModuleExport (this->getEngine ().getContext (), this->getDefinition (), "hsv2rgb");
    JS_AddModuleExport (this->getEngine ().getContext (), this->getDefinition (), "normalizeColor");
    JS_AddModuleExport (this->getEngine ().getContext (), this->getDefinition (), "expandColor");

    colorModules.emplace (this->m_instanceId, *this);
}

ColorModule::~ColorModule () { colorModules.erase (this->m_instanceId); }

// QuickJS wants a C module's export names declared when the module is created (JS_AddModuleExport) and their
// values set from its init function (JS_SetModuleExport), which runs when the module is first imported. Upstream had
// the two swapped: every set failed (no such export yet), so WEColor.* read undefined and each call threw
// "TypeError: not a function" (3263183365's day/night weights, every WEMath.mix fade script)
int wecolor_init (JSContext* ctx, JSModuleDef* m) {
    uint32_t id = 0;

    for (const auto& [instanceId, module] : colorModules) {
	if (module.getDefinition () == m) {
	    id = instanceId;
	}
    }

    JS_SetModuleExport (
	ctx, m, "rgb2hsv",
	JS_NewCFunctionMagic (
	    ctx, wecolor_rgb2hsv, "rgb2hsv", 1, JS_CFUNC_generic_magic, id
	)
    );

    JS_SetModuleExport (
	ctx, m, "hsv2rgb",
	JS_NewCFunctionMagic (
	    ctx, wecolor_hsv2rgb, "hsv2rgb", 1, JS_CFUNC_generic_magic, id
	)
    );

    JS_SetModuleExport (
	ctx, m, "normalizeColor",
	JS_NewCFunctionMagic (
	    ctx, wecolor_normalizecolor, "normalizeColor", 1, JS_CFUNC_generic_magic,
	    id
	)
    );

    JS_SetModuleExport (
	ctx, m, "expandColor",
	JS_NewCFunctionMagic (
	    ctx, wecolor_expandcolor, "expandColor", 1, JS_CFUNC_generic_magic,
	    id
	)
    );

    return 0;
}
