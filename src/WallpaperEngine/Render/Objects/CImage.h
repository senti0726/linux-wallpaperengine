#pragma once

#include <map>
#include <optional>

#include "CRenderable.h"
#include "WallpaperEngine/Render/CObject.h"
#include "WallpaperEngine/Render/Objects/Effects/CPass.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"

#include "WallpaperEngine/Render/Shaders/Shader.h"

#include "../TextureProvider.h"
#include "WallpaperEngine/Scripting/ScriptableObject.h"

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>
#include <vector>

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::Scripting;
namespace WallpaperEngine::Render::Objects::Effects {
class CMaterial;
class CPass;
} // namespace WallpaperEngine::Render::Objects::Effects

namespace WallpaperEngine::Render::Objects {
class CImage final : public CRenderable, public ScriptableObject {
    friend CObject;

public:
    /** WE's IAnimationLayer for animationlayers[index]: the `thisObject` of its scripts (3363252053 starts its
     * body's second layer at 93% with setFrame) */
    [[nodiscard]] size_t getPuppetLayerCount () const;
    [[nodiscard]] uint32_t getPuppetLayerFrameCount (size_t index) const;
    [[nodiscard]] float getPuppetLayerFrame (size_t index) const;
    [[nodiscard]] bool isPuppetLayerPlaying (size_t index) const;
    void setPuppetLayerFrame (size_t index, float frame);
    void playPuppetLayer (size_t index);
    void pausePuppetLayer (size_t index);
    void stopPuppetLayer (size_t index);

    CImage (Wallpapers::CScene& scene, const Image& image);
    ~CImage () override;

    void setup () override;
    void render () override;
    /** a text's effect layer: the text changed size, so the layer's own and its effects' buffers follow */
    void resizeLayer (const glm::vec2& size);
    /** a text's effect layer: where the buffer's centre sits from the origin (layer units, y up) */
    void setLayerOffset (const glm::vec2& offset) { this->m_puppetOffset = offset; }
    /** a visible compose layer with a visible effect: the scene leaves its children to it */
    [[nodiscard]] bool drawsChildren () const;

    [[nodiscard]] const Image& getImage () const;
    [[nodiscard]] glm::vec2 getSize () const;

    [[nodiscard]] GLuint getSceneSpacePosition () const;
    [[nodiscard]] GLuint getCopySpacePosition () const;
    [[nodiscard]] GLuint getPassSpacePosition () const;
    [[nodiscard]] GLuint getTexCoordCopy () const;
    [[nodiscard]] GLuint getTexCoordPass () const;

    [[nodiscard]] const float& getAlpha () const override;
    [[nodiscard]] const glm::vec3& getColor () const override;
    [[nodiscard]] const glm::vec4& getColor4 () const override;
    void updateColor4 ();

    /**
     * A puppet attachment point (MDAT) at the current scene time, in the puppet's own space
     * (centred, y up): the bone's pose times the point's own matrix
     */
    [[nodiscard]] std::optional<glm::mat4> puppetAttachment (const std::string& name) const;
    [[nodiscard]] const glm::vec3& getCompositeColor () const override;

    /**
     * Performs a ping-pong on the available framebuffers to be able to continue rendering things to them
     *
     * @param drawTo The framebuffer to use
     * @param asInput The last texture used as output (if needed)
     */
    void pinpongFramebuffer (std::shared_ptr<const CFBO>* drawTo, std::shared_ptr<const TextureProvider>* asInput);

protected:
    void setupPasses ();
    /** a lightshafts shape quad grows to hold its perspective points (WE draws the rays past the H x H square) */
    void extendShapeQuad (glm::vec2& size);
    /** picks the passes that are shown now and wires them up (blending, targets, inputs) */
    void routePasses ();
    /** routes again when a script or user property changed the layer's or an effect's visibility */
    void refreshRouting ();

    /** its own visible, and for a layer others sample its parents' too: when false it only feeds those layers */
    [[nodiscard]] bool isShown () const;
    /** runs a hidden layer's passes into its composite target for the objects that depend on it */
    void renderHiddenDependency ();
    void renderDependencyComposite ();
    /** copies a ping-pong buffer into _rt_imageLayerComposite_<id>_a, unless it already is that one */
    void copyToComposite (const std::shared_ptr<const CFBO>& from) const;

    void updateScreenSpacePosition ();
    /** a layer placed by the 3D camera; fullscreen layers and the bloom cover the screen whatever the view */
    [[nodiscard]] bool isInPerspective () const;
    /** a "perspective" layer of a flat scene, seen by Camera::getOverridePerspective */
    [[nodiscard]] bool isInOverridePerspective () const;
    /** turned about x or y, itself or by a parent: the 2D transform can't hold it */
    [[nodiscard]] bool isTilted () const;

private:
    struct PuppetBone {
	int parent = -1;
	glm::mat4 bindLocal = glm::mat4 (1.0f);
	/** the pose without animation layers, and what additive layers are measured from: the skeleton's stored
	 *  rest pose when it has one, else the bind pose */
	glm::mat4 restLocal = glm::mat4 (1.0f);
	glm::mat4 inverseBindWorld = glm::mat4 (1.0f);
    };

    struct PuppetAttachment {
	uint32_t bone = 0;
	glm::mat4 local = glm::mat4 (1.0f);
	glm::mat4 bindWorld = glm::mat4 (1.0f);
    };

    struct PuppetAnimationFrame {
	glm::vec3 position = {};
	glm::quat rotation = glm::quat (1.0f, 0.0f, 0.0f, 0.0f);
	glm::vec3 scale = glm::vec3 (1.0f);
    };

    struct PuppetAnimation {
	uint32_t id = 0;
	std::string name = {};
	/** "loop", "mirror" or "single" */
	std::string mode = "loop";
	float fps = 30.0f;
	/** length in frames; a looping track's last sample repeats its first */
	uint32_t frameCount = 0;
	/** keyframes indexed [bone][frame] */
	std::vector<std::vector<PuppetAnimationFrame>> tracks = {};
	std::vector<Data::Model::AnimationEvent> events = {};
    };

    /** a puppet animation layer's own clock, moved by its script (WE's IAnimationLayer: play, pause, setFrame) */
    struct PuppetLayerClock {
	/** frames added to time * fps * rate while playing */
	double offset = 0.0;
	/** the rate `offset` goes with; nothing until the first look at it */
	std::optional<float> rate = std::nullopt;
	bool playing = true;
	/** the frame it holds while paused or stopped */
	double held = 0.0;
	/** the unwrapped frame whose events have fired */
	double ticked = 0.0;
    };

    struct PuppetLayer {
	const PuppetAnimation* animation;
	float rate;
	float weight;
	bool additive;
	PuppetLayerClock clock;
    };

    bool loadPuppetMesh (const glm::vec2& size);
    /**
     * The mesh's texture coordinates are relative to the image, and a texture can be stored padded: without
     * atlas effects the mesh samples the texture itself, so they shrink to the part the image fills
     */
    void scalePuppetTexCoords ();
    bool loadPuppetAnimationData (const std::vector<char>& data, size_t mdlsOffset);
    [[nodiscard]] std::vector<PuppetLayer> activePuppetLayers () const;
    void updatePuppetAnimation ();
    /** reports the events the layers' animations passed since the last frame to the scripts */
    void passPuppetEvents ();
    void posePuppet (const std::vector<PuppetLayer>& layers, double time, std::vector<GLfloat>& positions) const;
    [[nodiscard]] std::vector<glm::mat4> posePuppetBones (const std::vector<PuppetLayer>& layers, double time) const;
    [[nodiscard]] glm::vec2 computePuppetCanvasSize (const glm::vec2& size);
    void updatePuppetPositionBuffer (const glm::vec2& size, const std::vector<GLfloat>& rawPositions);
    void setupPuppetGeometryCallback (Effects::CPass* pass) const;
    ResolvedTransform updateGeometryBuffers ();
    [[nodiscard]] glm::vec2 resolveGeometrySize (float sceneWidth, float sceneHeight, glm::vec3& origin) const;
    /**
     * The part of the scene a fullscreen layer covers (u0, v0, u1, v1). WE draws straight to the screen, so there it is
     * the screen; we draw the whole canvas and crop it afterwards. 3791967416's spotlight came out 1.34x too big
     */
    [[nodiscard]] glm::vec4 screenPart () const;
    void updateScenePosition (
	const glm::vec3& origin, const glm::vec2& size, const glm::vec3& scale, float sceneWidth, float sceneHeight
    );
    void uploadGeometryBuffers (const glm::vec2& size);
    void uploadLocalScenePosition ();
    [[nodiscard]] bool shouldRenderFinalPass (bool isLastPass) const;
    bool configurePassTarget (
	Effects::CPass* pass, std::shared_ptr<const CFBO>& drawTo,
	const std::shared_ptr<const TextureProvider>& asInput, std::shared_ptr<const TextureProvider>& effectInput,
	bool& inTargetEffectSequence
    );

    GLuint m_sceneSpacePosition;
    /** The scene quad in layer-local units (origin at the layer's origin, y up), as WE feeds a_Position to an
     * image's last effect pass; m_modelViewProjectionScreenLocal places it. A "Vertex" mode transform effect
     * scales a_Position about local 0.5: with scene positions it scaled about the scene centre (2276724486) */
    GLuint m_sceneLocalPosition = GL_NONE;
    glm::mat4 m_modelViewProjectionScreenLocal = {};
    glm::mat4 m_modelViewProjectionScreenLocalInverse = {};
    // the buffer the final pass would draw to were it not the last; see renderDependencyComposite
    std::shared_ptr<const CFBO> m_finalOffscreenFBO = nullptr;
    // the extra pass that blends a layer with a colorBlendMode onto the scene, last in m_passes
    Effects::CPass* m_colorBlendPass = nullptr;
    // the last pass's matrix while a compose layer draws this layer into its buffer (renderInto)
    glm::mat4 m_redirectMVP = glm::mat4 (1.0f);
    glm::mat4 m_redirectMVPInverse = glm::mat4 (1.0f);
    void renderComposeChildren (const std::shared_ptr<const CFBO>& fbo);
    glm::mat4 m_lightModelScreenLocal = glm::mat4 (1.0f);
    /** WE's effect matrices (updateEffectMatrices): a pass that draws into a buffer still tells its shader where the
     * layer is on the screen and in the world */
    struct EffectMatrices {
	glm::mat4 mvp = glm::mat4 (1.0f);
	glm::mat4 mvpInverse = glm::mat4 (1.0f);
	glm::mat4 model = glm::mat4 (1.0f);
    };
    EffectMatrices m_effectPass = {};
    EffectMatrices m_effectCopy = {};
    glm::mat4 m_effectTextureProjection = glm::mat4 (1.0f);
    glm::mat4 m_effectTextureProjectionInverse = glm::mat4 (1.0f);
    glm::mat4 m_layerModel = glm::mat4 (1.0f);
    void updateEffectMatrices (const glm::vec3& scale);
    GLuint m_copySpacePosition;
    GLuint m_passSpacePosition;
    GLuint m_texcoordCopy;
    GLuint m_texcoordPass;
    GLuint m_puppetSpacePosition = GL_NONE;
    GLuint m_puppetTexCoord = GL_NONE;
    GLuint m_puppetIndices = GL_NONE;
    GLsizei m_puppetIndexCount = 0;
    /** size of the material's texture when a user's picture took its place */
    std::optional<glm::vec2> m_replacedTextureSize = std::nullopt;
    bool m_hasPuppetMesh = false;
    /**
     * A puppet with effects runs them on its texture (the sprite atlas the effects' masks are painted
     * on) and draws the result through the deformed mesh last, as WE does. Before 2026-11-06 the mesh
     * was drawn first and the effects ran on the assembled picture with atlas-space masks:
     * 3460798524's eye colour, blink shake and waterwaves all landed on the wrong parts.
     */
    bool m_atlasEffects = false;
    /** slot 0 = the previous pass, for the final mesh draw (its material names the raw texture) */
    TextureMap m_atlasBinds = { { 0, "previous" } };
    /** a puppet with a colorBlendMode: the scene behind it, copied before its mesh pass (m_passes.back ()) */
    std::shared_ptr<const CFBO> m_meshBackdrop = nullptr;
    std::vector<GLfloat> m_puppetRawPositions = {};
    std::vector<GLfloat> m_puppetRawTexCoords = {};
    std::vector<glm::uvec4> m_puppetVertexBones = {};
    std::vector<glm::vec4> m_puppetVertexWeights = {};
    std::vector<GLfloat> m_puppetSkinnedPositions = {};
    std::vector<PuppetBone> m_puppetBones = {};
    /** the skeleton stores a rest pose of its own (older MDLS files): then even a puppet without animations is posed */
    bool m_puppetHasRest = false;
    std::map<std::string, PuppetAttachment> m_puppetAttachments = {};
    std::vector<PuppetAnimation> m_puppetAnimations = {};
    /** indexed like the image's animationlayers */
    /** mutable: followPuppetRate () */
    mutable std::vector<PuppetLayerClock> m_puppetLayerClocks = {};
    [[nodiscard]] const PuppetAnimation* puppetLayerAnimation (size_t index) const;
    [[nodiscard]] double puppetLayerRawFrame (size_t index) const;
    /** keeps the layer's frame where it was when its rate changes (a timeline or a user property on it) */
    void followPuppetRate (size_t index) const;
    glm::vec2 m_puppetSize = {};
    /** centre of the puppet canvas in mesh units (y up), away from the origin only when it was clipped to the screen */
    glm::vec2 m_puppetOffset = {};

    glm::mat4 m_modelViewProjectionScreen = {};
    glm::mat4 m_modelViewProjectionPass = {};
    glm::mat4 m_modelViewProjectionCopy = {};
    glm::mat4 m_modelViewProjectionScreenInverse = {};
    /** Screen projection for a puppet mesh drawn straight to the screen (no effects): maps its
     * FBO-local positions onto the object's scene quad first */
    glm::mat4 m_puppetModelViewProjectionScreen = {};
    glm::mat4 m_puppetModelViewProjectionScreenInverse = {};
    glm::mat4 m_modelViewProjectionPassInverse = {};
    glm::mat4 m_modelViewProjectionCopyInverse = {};

    glm::mat4 m_modelMatrix = {};
    glm::mat4 m_viewProjectionMatrix = {};
    /** g_ModelMatrix for scenes with light objects: vertex -> WE world space (scene px, origin bottom-left,
     * y up), the space light origins are in, so v_WorldPos and the lights meet. Copy/effect passes draw
     * layer-local positions, the final pass the fork's centred y-down scene positions */
    glm::mat4 m_lightModelCopy = glm::mat4 (1.0f);
    glm::mat4 m_lightModelScreen = glm::mat4 (1.0f);
    /** Lit shaders place vertices with g_ViewProjectionMatrix * world, so each pass gets
     * projection * inverse(model): the same clip position as before, only v_WorldPos moves. Refreshed every
     * frame (updateScreenSpacePosition); reserved in setupPasses so the pointers handed out stay valid */
    struct LightPassMatrices {
	const glm::mat4* projection;
	const glm::mat4* model;
	glm::mat4 viewProjection;
    };
    std::vector<LightPassMatrices> m_lightPassMatrices = {};
    void updateLightPassMatrices ();

    std::shared_ptr<const CFBO> m_mainFBO = nullptr;
    std::shared_ptr<const CFBO> m_subFBO = nullptr;
    /** every buffer sized from the layer, with its effect's declaration (null: the layer's own size) (resizeLayer) */
    std::vector<std::pair<std::shared_ptr<CFBO>, const FBO*>> m_layerSizedFBOs = {};
    std::shared_ptr<const CFBO> m_currentMainFBO = nullptr;
    std::shared_ptr<const CFBO> m_currentSubFBO = nullptr;

    const Image& m_image;

    struct PassEntry {
	Effects::CPass* pass;
	/** the effect's scripted "visible", nullptr when it is always shown */
	const DynamicValue* visible;
	/** as created, before routePasses moves the first pass's mode to the last */
	BlendingMode blending;
	bool routed = false;
    };
    /** every pass that was built (owns them); m_passes is the part shown now */
    std::vector<PassEntry> m_allPasses = {};
    std::vector<Effects::CPass*> m_passes = {};
    bool m_routedVisible = false;
    /** a solid layer with an explicit "size": "0 0": never drawn (see the constructor) */
    bool m_zeroSize = false;
    /** scripts' "size" property */
    DynamicValue m_scriptSize = DynamicValue (glm::vec2 (0.0f));
    /** `alignment` as scripts see and set it: the Workshop's audio bars pick "bottom" at run time */
    DynamicValue m_alignment;
    [[nodiscard]] bool isAligned (const char* side) const {
	// a fullscreen layer is always the whole screen (2311315748's VHS has "bottom": the picture showed twice)
	return !this->m_image.model->fullscreen && this->m_alignment.getString ().find (side) != std::string::npos;
    }
    std::vector<MaterialPassUniquePtr> m_virtualPassess = {};

    glm::vec4 m_pos = {};
    glm::vec3 m_sceneCenter = {};
    glm::vec3 m_rotationPivot = {};
    glm::vec4 m_neutralColor4 = { 1.0f, 1.0f, 1.0f, 1.0f };
    glm::vec3 m_color3 = { 1.0f, 1.0f, 1.0f };
    glm::vec4 m_color4 = { 1.0f, 1.0f, 1.0f, 1.0f };
    glm::vec2 m_size = {};

    bool m_initialized = false;
    /** false for an overlay's filtered-out image: its texture (a video) was never started */
    bool m_textureInUse = false;

    struct {
	struct {
	    MaterialUniquePtr material;
	    ImageEffectPassOverrideUniquePtr override;
	} colorBlending;
	std::vector<MaterialUniquePtr> compatibilityMaterials = {};
	std::vector<ImageEffectPassOverrideUniquePtr> compatibilityOverrides = {};
    } m_materials;
};
} // namespace WallpaperEngine::Render::Objects
