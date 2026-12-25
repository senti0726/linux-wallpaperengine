#include "WallpaperParser.h"

#include "ObjectParser.h"
#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Data/Model/Wallpaper.h"
#include "WallpaperEngine/FileSystem/Container.h"
#include "WallpaperEngine/Logging/Log.h"

using namespace WallpaperEngine::Data::Parsers;

WallpaperUniquePtr WallpaperParser::parse (const JSON& file, Project& project) {
    switch (project.type) {
	case Project::Type_Scene:
	    return parseScene (file, project);
	case Project::Type_Video:
	    return parseVideo (file, project);
	case Project::Type_Web:
	    return parseWeb (file, project);
	default:
	    sLog.exception ("Unexpected project type value found... This is likely a bug");
    }
}

SceneUniquePtr WallpaperParser::parseScene (const JSON& file, Project& project) {
    const auto scene = WallpaperEngine::Data::JSON::parseFile (project.assetLocator->readString (file));
    const auto camera = scene.require ("camera", "Scenes must have a camera section");
    const auto general = scene.require ("general", "Scenes must have a general section");
    const auto projectionOpt = general.optional ("orthogonalprojection");
    const bool projectionIsAuto = !projectionOpt.has_value () || projectionOpt->optional ("auto", false);
    // a perspective scene ("orthogonalprojection": null) keeps its near, far and fov in "general"
    const bool perspective = general.contains ("orthogonalprojection") && general["orthogonalprojection"].is_null ();
    const auto& lens = perspective ? general : camera;
    const auto objects = scene.require ("objects", "Scenes must have an objects section");
    const auto& properties = project.properties;
    // An "hdr" scene: WE renders it in float and blooms with the bloomhdr* values (threshold 1.0
    // and strength ~0.4 typically), not bloomstrength/bloomthreshold, which stay in the file from
    // the editor's LDR mode (3444010160: strength 10 over 0.59 blew every highlight out). The
    // scene then renders into half-float framebuffers and blooms through CScene::renderHdrBloom.
    // Only with bloom on too: WE 2.9.23 leaves its HDR mode without it (measured: layer brightness stops counting)
    const bool hdr = general.optional ("hdr", false) && general.user ("bloom", properties, false)->value->getBool ();

    // TODO: FIND IF THESE DEFAULTS ARE SENSIBLE OR NOT AND PERFORM PROPER VALIDATION WHEN CAMERA PREVIEW AND CAMERA
    // PARALLAX ARE PRESENT

    return std::make_unique <Scene> (
        WallpaperData {
            .filename = "",
            .project = project
        }, SceneData {
            .colors = {
                .ambient  = general.user ("ambientcolor", properties, glm::vec3 (0.0f)),
                .skylight = general.user ("skylightcolor", properties, glm::vec3 (0.0f)),
                .clear = general.user ("clearcolor", properties, glm::vec3 (1.0f)),
                .clearEnabled = general.user ("clearenabled", properties, true),
            },
            .fogDistance = {
                .enabled = general.user ("fogdistance", properties, false),
                .color = general.user ("fogdistancecolor", properties, glm::vec3 (1.0f)),
                .start = general.user ("fogdistancestart", properties, 0.0f),
                .end = general.user ("fogdistanceend", properties, 1000.0f),
                .startDensity = general.user ("fogdistancestartdensity", properties, 0.0f),
                .endDensity = general.user ("fogdistanceenddensity", properties, 1.0f),
            },
            .fogHeight = {
                .enabled = general.user ("fogheight", properties, false),
                .color = general.user ("fogheightcolor", properties, glm::vec3 (1.0f)),
                .start = general.user ("fogheightstart", properties, 0.0f),
                .end = general.user ("fogheightend", properties, 1000.0f),
                .startDensity = general.user ("fogheightstartdensity", properties, 0.0f),
                .endDensity = general.user ("fogheightenddensity", properties, 1.0f),
            },
            .camera = {
                .fade = general.user ("camerafade", properties, false),
                .preview = general.optional ("camerapreview", false),
                .bloom = {
                    .enabled = general.user ("bloom", properties, false),
                    // WE's scene constructor FUN_140186c90 sets the general defaults (property table at
                    // 0x14019a03d gives the offsets): bloomstrength +0x3bc = 2.0, bloomthreshold +0x3c0 = 0.65,
                    // bloomhdrstrength 2.0, bloomhdrthreshold 1.0. 0/0 left `bloom: true` scenes flat (820654165)
                    .strength = general.user (hdr ? "bloomhdrstrength" : "bloomstrength", properties, 2.0f),
                    .threshold = general.user (hdr ? "bloomhdrthreshold" : "bloomthreshold", properties, hdr ? 1.0f : 0.65f),
                    // these four can be bound to a user property ({"user": ..., "value": ...}) like their
                    // neighbours; a plain optional() threw on that object (workshop 3085606089, 3477054430)
                    .hdrScatter = general.user ("bloomhdrscatter", properties, 1.0f)->value->getFloat (),
                    .hdrFeather = general.user ("bloomhdrfeather", properties, 0.1f)->value->getFloat (),
                    .hdrIterations = general.user ("bloomhdriterations", properties, 8)->value->getInt (),
                    .tint = general.user ("bloomtint", properties, glm::vec3 (1.0f))->value->getVec3 (),
                },
                .parallax = {
                    .enabled = general.user ("cameraparallax", properties, false),
                    .amount = general.user ("cameraparallaxamount", properties, 1.0f),
                    .delay = general.user ("cameraparallaxdelay", properties, 0.0f),
                    .mouseInfluence = general.user ("cameraparallaxmouseinfluence", properties, 1.0f),
                },
                .shake = {
                    .enabled = general.user ("camerashake", properties, false),
                    .amplitude = general.user ("camerashakeamplitude", properties, 0.0f),
                    .roughness = general.user ("camerashakeroughness", properties, 0.0f),
                    .speed = general.user ("camerashakespeed", properties, 0.0f),
                },
                .configuration = {
                    .center = camera.require <glm::vec3> ("center", "Camera must have a center position"),
                    .eye = camera.require <glm::vec3> ("eye", "Camera must have an eye position"),
                    .up = camera.require <glm::vec3> ("up", "Camera must have an up position"),
                },
                .projection = {
                    .width  = projectionIsAuto ? 0 : projectionOpt->require <int> ("width",  "Projection must have a width"),
                    .height = projectionIsAuto ? 0 : projectionOpt->require <int> ("height", "Projection must have a height"),
                    .isAuto = projectionIsAuto,
                    .nearz = lens.user ("nearz", properties, perspective ? 0.01f : 0.0f),
                    .farz = lens.user ("farz", properties, perspective ? 10000.0f : 1000.0f),
                    .fov = lens.user ("fov", properties, 50.0f),
                    // the fov WE gives flags-4 (perspective) particle systems in an orthographic scene;
                    // absent means 95 (WE decompile, session 32: 1444077782 has none and draws at 95)
                    .perspectiveOverrideFov = general.user ("perspectiveoverridefov", properties, 95.0f),
                    .zoom = general.user ("zoom", properties, 1.0f),
                    .isOrthogonal = projectionOpt.has_value () && !projectionOpt->is_null (),
                    .isPerspective = perspective,
                    .transparentSorting = general.user ("transparentsorting", properties, false)
                }
            },
            .objects = parseObjects (objects, project),
            .hdr = hdr,
            .version = scene.optional ("version", 0),
        }
    );
}

VideoUniquePtr WallpaperParser::parseVideo (const JSON& file, Project& project) {
    return std::make_unique<Video> (WallpaperData { .filename = file, .project = project });
}

WebUniquePtr WallpaperParser::parseWeb (const JSON& file, Project& project) {
    return std::make_unique<Web> (WallpaperData {
	.filename = file,
	.project = project,
    });
}

ObjectList WallpaperParser::parseObjects (const JSON& objects, const Project& project) {
    ObjectList result = {};

    for (const auto& cur : objects) {
	result.emplace_back (ObjectParser::parse (cur, project));
	result.back ()->initialConfig = cur.dump (-1, ' ', false, JSON::error_handler_t::replace);
    }

    return result;
}