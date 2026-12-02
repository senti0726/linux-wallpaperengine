#pragma once

#include "WallpaperEngine/Render/Wallpapers/CScene.h"
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "WallpaperEngine/Data/Model/Wallpaper.h"

namespace WallpaperEngine::Render::Wallpapers {
class CScene;
}

namespace WallpaperEngine::Render {
using namespace WallpaperEngine::Data::Model;

class Camera {
public:
    Camera (Wallpapers::CScene& scene, const SceneData::Camera& camera);
    ~Camera ();

    void setOrthogonalProjection (const float width, const float height);
    /**
     * Moves the view: WE draws a flat scene's point p (0..W, 0..H, y up) at c + zoom * (R(-angle) * (p - position) - c),
     * c the canvas centre. position and angle are the active camera object's, zoom its zoom times general.zoom
     */
    void setView (const glm::vec2& position, float angle, float zoom);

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
    const SceneData::Camera& m_camera;
    Wallpapers::CScene& m_scene;
};
} // namespace WallpaperEngine::Render
