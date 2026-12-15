#pragma once

#include "WallpaperEngine/Render/Wallpapers/CScene.h"
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <utility>

#include "WallpaperEngine/Data/Model/Wallpaper.h"

namespace WallpaperEngine::Render::Wallpapers {
class CScene;
}

namespace WallpaperEngine::Render {
using namespace WallpaperEngine::Data::Model;

class Camera {
public:
    /** scene.json's camera, WE world: what a 3D scene without a camera object looks through. Scripts can move it */
    struct StaticView {
	glm::vec3 eye;
	glm::vec3 center;
	glm::vec3 up;
    };

    Camera (Wallpapers::CScene& scene, const SceneData::Camera& camera);
    ~Camera ();

    void setOrthogonalProjection (const float width, const float height);
    /**
     * A 3D scene ("orthogonalprojection": null): the canvas is the output, its fork space is WE's world with y
     * turned down (no centring) and setPerspectiveView gives the projection every frame
     */
    void setPerspectiveCanvas (float width, float height);
    /** view: WE world (y up) to eye space; fov: vertical, degrees */
    void setPerspectiveView (const glm::mat4& view, float fov, float zoom);
    /**
     * Moves the view: WE draws a flat scene's point p (0..W, 0..H, y up) at c + zoom * (R(-angle) * (p - position) - c),
     * c the canvas centre. position and angle are the active camera object's, zoom its zoom times general.zoom
     */
    void setView (const glm::vec2& position, float angle, float zoom);

    [[nodiscard]] const StaticView& getStaticView () const { return this->m_staticView; }
    void setStaticView (const StaticView& view) { this->m_staticView = view; }

    [[nodiscard]] const glm::vec3& getCenter () const;
    [[nodiscard]] const glm::vec3& getEye () const;
    [[nodiscard]] const glm::vec3& getUp () const;
    /** projection with the view's position, angle and zoom */
    [[nodiscard]] const glm::mat4& getProjection () const;
    /** projection of the bare canvas, for what covers the screen whatever the view (bloom, fullscreen layers) */
    [[nodiscard]] const glm::mat4& getCanvasProjection () const;
    /** the active camera object's position, WE coordinates (y up); 0, 0 without one */
    [[nodiscard]] const glm::vec2& getViewPosition () const;
    [[nodiscard]] float getViewAngle () const;
    [[nodiscard]] float getZoom () const;
    [[nodiscard]] const glm::mat4& getLookAt () const;
    /** perspective scenes: WE world to clip space (y down on screen, as the scene buffer is), and the eye in it */
    [[nodiscard]] const glm::mat4& getWorldViewProjection () const { return this->m_worldViewProjection; }
    [[nodiscard]] const glm::vec3& getWorldEye () const { return this->m_worldEye; }
    /** WE world-space (y up) camera basis, matching FUN_14017ba80 (+0x190/+0x19c/+0x1a8) */
    [[nodiscard]] const glm::vec3& getWorldViewForward () const { return this->m_worldViewForward; }
    [[nodiscard]] const glm::vec3& getWorldViewRight () const { return this->m_worldViewRight; }
    [[nodiscard]] const glm::vec3& getWorldViewUp () const { return this->m_worldViewUp; }
    /** flat scenes: the fork's flat space (centred, y down) to clip space, and the eye in it, for plain layers */
    [[nodiscard]] std::pair<glm::mat4, glm::vec3> getFlat () const;
    /** the same for what WE shows in perspective inside a flat scene: flags-4 particles, models with "perspective" */
    [[nodiscard]] std::pair<glm::mat4, glm::vec3> getOverridePerspective () const;
    [[nodiscard]] Wallpapers::CScene& getScene () const;
    [[nodiscard]] bool isOrthogonal () const;
    [[nodiscard]] float getWidth () const;
    [[nodiscard]] float getHeight () const;
    [[nodiscard]] float getFov () const;
    [[nodiscard]] float getPerspectiveOverrideFov () const;
    [[nodiscard]] float getNearZ () const;
    [[nodiscard]] float getFarZ () const;

private:
    float m_width;
    float m_height;
    bool m_isOrthogonal = false;
    glm::mat4 m_projection = {};
    glm::mat4 m_canvasProjection = {};
    glm::vec2 m_viewPosition = { 0.0f, 0.0f };
    float m_viewAngle = 0.0f;
    float m_zoom = 1.0f;
    glm::mat4 m_lookat = {};
    glm::mat4 m_worldViewProjection = glm::mat4 (1.0f);
    glm::vec3 m_worldEye = glm::vec3 (0.0f);
    glm::vec3 m_worldViewForward = { 0.0f, 0.0f, -1.0f };
    glm::vec3 m_worldViewRight = { 1.0f, 0.0f, 0.0f };
    glm::vec3 m_worldViewUp = { 0.0f, 1.0f, 0.0f };
    StaticView m_staticView;
    const SceneData::Camera& m_camera;
    Wallpapers::CScene& m_scene;
};
} // namespace WallpaperEngine::Render
