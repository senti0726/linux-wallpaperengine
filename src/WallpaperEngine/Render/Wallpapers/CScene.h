#pragma once

#include <map>
#include <set>

#include "WallpaperEngine/Render/Camera.h"

#include "WallpaperEngine/Render/CWallpaper.h"
#include "WallpaperEngine/Scripting/ScriptEngine.h"

namespace WallpaperEngine::Render {
class Camera;
class CObject;
}
namespace WallpaperEngine::Render::Objects {
class CLight;
}

namespace WallpaperEngine::Render::Wallpapers {
using namespace WallpaperEngine::Data::Model;

class CScene final : public CWallpaper {
public:
    /**
     * The scene's lights packed as WE's uniform arrays, refreshed every frame. Sizes are fixed at load from
     * the scene data (shaders compile against them before every light object exists)
     */
    struct LightArrays {
	std::vector<glm::vec4> pointColor, pointOrigin;
	std::vector<glm::vec4> spotColor, spotOrigin, spotDirection, spotExponent;
	std::vector<glm::vec4> tubeColor, tubeOriginA, tubeOriginB;
	std::vector<glm::vec4> directionalColor, directionalDirection;
	/** genericimage2's fixed 4-light model (older lit layers): g_LightsPosition[4] (world xyz) and
	 * g_LightsColorPremultiplied[3] (light i's rgb in [i].rgb, light 3's rgb in the three .w).
	 * Sized only when the scene has point lights */
	std::vector<glm::vec3> legacyPosition;
	std::vector<glm::vec4> legacyColor;
	[[nodiscard]] bool empty () const {
	    return pointColor.empty () && spotColor.empty () && tubeColor.empty () && directionalColor.empty ();
	}
    };
    [[nodiscard]] const LightArrays& getLightArrays () const { return this->m_lightArrays; }
    /** perspective scenes: slot of the directional light that casts shadows, -1 = none */
    [[nodiscard]] int getShadowedDirectional () const { return this->m_shadowedDirectional; }
    /** world to the clip space of one cascade of its shadow map */
    [[nodiscard]] const glm::mat4& getShadowMatrix (int cascade) const { return this->m_shadowMatrices[cascade]; }

    CScene (
	const Wallpaper& wallpaper, RenderContext& context, AudioContext& audioContext,
	const WallpaperState::TextureUVsScaling& scalingMode, const uint32_t& clampMode
    );

    ~CScene () override;

    [[nodiscard]] Scripting::ScriptEngine& getScriptEngine () const;
    [[nodiscard]] Camera& getCamera () const;

    [[nodiscard]] const Scene& getScene () const;

    /** The wallpaper's user-configurable properties, exposed to scene scripts as engine.userProperties */
    [[nodiscard]] const Properties& getProperties () const;

    [[nodiscard]] int getWidth () const override;
    [[nodiscard]] int getHeight () const override;
    [[nodiscard]] int getPixelWidth () const override;
    [[nodiscard]] int getPixelHeight () const override;

    // Time accessors used by dynamic text layers (CText + ScriptEngine).
    // Read from the application-wide g_SceneTime/g_SceneTimeLast globals that other
    // renderers already consume via extern (e.g. CParticle).
    [[nodiscard]] double getTime () const;
    [[nodiscard]] float getDeltaTime () const;
    [[nodiscard]] float getFps () const;

    const glm::vec2* getMousePosition () const;
    const glm::vec2* getMousePositionLast () const;
    const glm::vec2* getMousePositionNormalized () const;
    const glm::vec4* getPointerState () const;
    const glm::vec2* getParallaxDisplacement () const;
    const glm::vec2* getParallaxPosition () const;

    [[nodiscard]] const std::vector<CObject*>& getObjectsByRenderOrder () const;
    /** every object by id, drawn or not (sound layers, groups) */
    [[nodiscard]] const std::map<int, CObject*>& getObjects () const { return this->m_objects; }
    [[nodiscard]] const CObject* getObject (int id) const;
    /**
     * Overlay mode (--only-object): true when neither the object nor any of its ancestors is in the list, so
     * it is never drawn and its videos never start. Works on the scene data, so it can be asked while the
     * render objects are still being created
     */
    [[nodiscard]] bool isFilteredOut (const Object& object) const;
    /** true when some object names this id in its "dependencies" */
    [[nodiscard]] bool isDependency (int id) const;
    /** layers a compose (passthrough) layer draws into its own buffer, in render order, or nullptr */
    [[nodiscard]] const std::vector<CObject*>* getComposeChildren (int id) const;
    /**
     * thisScene.createLayer (): adds a layer from scene.json-style data and starts its scripts. Returns nullptr when
     * it can't be created. Without an index it is drawn last
     */
    CObject* createLayer (JSON config, std::optional<int> index);
    /** thisScene.sortLayer (): moves a layer to a place in the draw order */
    bool sortLayer (const CObject& object, int index);
    /** thisScene.destroyLayer (): the layer and its children are no longer drawn or scripted. Kept in memory, since
     * scripts may still hold them */
    void destroyLayer (const CObject& object);
    [[nodiscard]] bool isDestroyed (int id) const { return this->m_destroyedLayers.contains (id); }
    /** the scene loop's skip rules (debug filters, hidden parents), for objects a compose layer draws */
    [[nodiscard]] bool shouldDraw (const CObject& object) const;
    /** true when any ancestor (usually a group) is hidden: WE hides a hidden parent's children too */
    [[nodiscard]] bool isHiddenByParent (const CObject& object) const;

protected:
    void renderFrame (const glm::ivec4& viewport) override;
    void updateMouse (const glm::ivec4& viewport);

    friend class CWallpaper;

private:
    mutable std::map<int, bool> m_filteredOut;
    std::set<int> m_dependencyIds;
    /** compose layer id -> the layers it draws into its buffer; child id -> that compose layer's id */
    std::map<int, std::vector<CObject*>> m_composeChildren;
    std::map<int, int> m_composeOwner;
    Render::CObject* createObject (const Object& object);
    Render::CObject* dispatchObjectType (const Object& object);
    void addObjectToRenderOrder (const Object& object);
    /** hands an object to the compose layer it is drawn in, if it has one */
    void attachToComposeLayer (CObject* object);
    /** "hdr" scenes: WE's float bloom (hdr_downsample/hdr_upsample chain, combine_hdr) over the scene FBO */
    void setupHdrBloom ();
    void renderHdrBloom ();
    /** counts the scene's lights per kind and gives each its slot, before any object is created */
    void setupLightSlots ();
    void setupSceneSettings ();
    void updateLights ();
    /** draws the models into the shadow map of the directional light, from where the camera is now */
    void renderShadows ();
    /** points the camera at what the last visible camera object sees (WE FUN_1401891a0) */
    void updateCamera ();
    /** this frame's draw order: the file's, except in a perspective scene with "transparentsorting" */
    [[nodiscard]] std::vector<CObject*> getFrameDrawOrder () const;

    std::unique_ptr<Scripting::ScriptEngine> m_scriptEngine;
    std::unique_ptr<Camera> m_camera;
    /** perspective scenes only: depth of the scene buffer */
    GLuint m_depthBuffer = GL_NONE;
    /** perspective scenes only: where the camera looks, WE world axes */
    glm::vec3 m_cameraForward = { 0.0f, 0.0f, -1.0f };
    ObjectUniquePtr m_bloomObjectData;
    CObject* m_bloomObject = nullptr;
    ObjectUniquePtr m_settingsObjectData;
    std::map<int, CObject*> m_objects = {};
    /** Objects createObject is in the middle of creating */
    std::set<int> m_creating = {};
    /** the data of layers scripts created */
    std::vector<ObjectUniquePtr> m_createdLayers = {};
    std::set<int> m_destroyedLayers = {};
    int m_nextLayerId = 0;
    LightArrays m_lightArrays;
    /** object id -> slot in its kind's arrays */
    std::map<int, int> m_lightSlots = {};
    std::vector<Objects::CLight*> m_lights = {};
    int m_shadowedDirectional = -1;
    glm::mat4 m_shadowMatrices[3] = { glm::mat4 (1.0f), glm::mat4 (1.0f), glm::mat4 (1.0f) };
    GLuint m_shadowMap = GL_NONE;
    GLuint m_shadowFramebuffer = GL_NONE;
    GLuint m_shadowProgram = GL_NONE;
    std::vector<CObject*> m_objectsByRenderOrder = {};
    std::vector<DynamicValue*> m_scriptedValues = {};
    glm::vec2 m_mousePosition = {};
    glm::vec2 m_mousePositionLast = {};
    bool m_mousePositionKnown = false;
    glm::vec2 m_mousePositionNormalized = {};
    /** g_PointerState: left button down, down, pressed this frame, 0 */
    glm::vec4 m_pointerState = {};
    glm::vec2 m_parallaxDisplacement = {};
    /** g_ParallaxPosition: camera parallax point in 0..1, (0.5, 0.5) at rest */
    glm::vec2 m_parallaxPosition = { 0.5f, 0.5f };
    std::shared_ptr<const CFBO> _rt_4FrameBuffer = nullptr;
    std::shared_ptr<const CFBO> _rt_8FrameBuffer = nullptr;
    std::shared_ptr<const CFBO> _rt_Bloom = nullptr;
    std::shared_ptr<const CFBO> _rt_shadowAtlas = nullptr;
    /** HDR bloom: the scene brought down to the output's size (empty when it already is) */
    std::vector<std::shared_ptr<const CFBO>> m_hdrInputs = {};
    /** HDR bloom: half-float chain, level 0 at half the output size, each next level half again */
    std::vector<std::shared_ptr<const CFBO>> m_hdrLevels = {};
    std::shared_ptr<const CFBO> m_hdrResolve = nullptr;
    GLuint m_hdrBloomProgram = GL_NONE;
    GLuint m_hdrDownProgram = GL_NONE;
    GLuint m_hdrUpProgram = GL_NONE;
    GLuint m_hdrUpBicubicProgram = GL_NONE;
    GLuint m_hdrCombineProgram = GL_NONE;
    /** framebuffer pixels per projection unit: >1 when the projection is smaller than the output */
    float m_renderScale = 1.0f;
};
} // namespace WallpaperEngine::Render::Wallpaper
