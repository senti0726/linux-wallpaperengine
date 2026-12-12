#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "Camera.h"

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render;

Camera::Camera (Wallpapers::CScene& scene, const SceneData::Camera& camera) :
    m_width (0), m_height (0), m_staticView { camera.configuration.eye, camera.configuration.center, camera.configuration.up },
    m_camera (camera), m_scene (scene) {
    // get the lookat position
    // TODO: ENSURE THIS IS ONLY USED WHEN NOT DOING AN ORTOGRAPHIC CAMERA AS IT THROWS OFF POINTS
    this->m_lookat = glm::lookAt (this->getEye (), this->getCenter (), this->getUp ());
}

Camera::~Camera () = default;

const glm::vec3& Camera::getCenter () const { return this->m_camera.configuration.center; }

const glm::vec3& Camera::getEye () const { return this->m_camera.configuration.eye; }

const glm::vec3& Camera::getUp () const { return this->m_camera.configuration.up; }

const glm::mat4& Camera::getProjection () const { return this->m_projection; }

const glm::mat4& Camera::getCanvasProjection () const { return this->m_canvasProjection; }

const glm::vec2& Camera::getViewPosition () const { return this->m_viewPosition; }

float Camera::getViewAngle () const { return this->m_viewAngle; }

float Camera::getZoom () const { return this->m_zoom; }

const glm::mat4& Camera::getLookAt () const { return this->m_lookat; }

bool Camera::isOrthogonal () const { return this->m_isOrthogonal; }

Wallpapers::CScene& Camera::getScene () const { return this->m_scene; }

float Camera::getWidth () const { return this->m_width; }

float Camera::getHeight () const { return this->m_height; }

float Camera::getFov () const { return this->m_camera.projection.fov->value->getFloat (); }

float Camera::getPerspectiveOverrideFov () const {
    return this->m_camera.projection.perspectiveOverrideFov->value->getFloat ();
}

float Camera::getNearZ () const { return this->m_camera.projection.nearz->value->getFloat (); }

float Camera::getFarZ () const { return this->m_camera.projection.farz->value->getFloat (); }

void Camera::setOrthogonalProjection (const float width, const float height) {
    this->m_width = width;
    this->m_height = height;

    float nearz = this->m_camera.projection.nearz->value->getFloat ();
    float farz = this->m_camera.projection.farz->value->getFloat ();

    this->m_canvasProjection
	= glm::ortho<float> (-width / 2.0, width / 2.0, -height / 2.0, height / 2.0, nearz, farz);
    // cancels the look-at's move to the scene camera's eye: WE ignores that eye in a flat scene (1348279970,
    // 2406282996 have one and match WE with it cancelled)
    this->m_canvasProjection = glm::translate (this->m_canvasProjection, this->getEye ());
    this->m_projection = this->m_canvasProjection;
    this->m_isOrthogonal = true;
}

void Camera::setPerspectiveCanvas (const float width, const float height) {
    this->m_width = width;
    this->m_height = height;
    this->m_isOrthogonal = false;
    this->m_lookat = glm::mat4 (1.0f);
    this->m_canvasProjection
	= glm::ortho<float> (-width / 2.0f, width / 2.0f, -height / 2.0f, height / 2.0f, -1000.0f, 1000.0f);
    this->setPerspectiveView (
	glm::lookAt (this->getEye (), this->getCenter (), this->getUp ()), this->getFov (), 1.0f
    );
}

void Camera::setPerspectiveView (const glm::mat4& view, const float fov, const float zoom) {
    const glm::mat4 flip = glm::scale (glm::mat4 (1.0f), { 1.0f, -1.0f, 1.0f });
    glm::mat4 projection = glm::perspective (
	glm::radians (fov), this->m_width / this->m_height, this->getNearZ (), this->getFarZ ()
    );
    projection[0][0] *= zoom;
    projection[1][1] *= zoom;
    this->m_worldViewProjection = flip * projection * view;
    this->m_worldEye = glm::vec3 (glm::inverse (view)[3]);
    this->m_projection = this->m_worldViewProjection * flip;
}

void Camera::setView (const glm::vec2& position, const float angle, const float zoom) {
    if (position == this->m_viewPosition && angle == this->m_viewAngle && zoom == this->m_zoom) {
	return;
    }

    this->m_viewPosition = position;
    this->m_viewAngle = angle;
    this->m_zoom = zoom;

    // fork scene space is centred and y down: q = F (p - c), F = diag (1, -1)
    const glm::vec3 centre { this->m_width / 2.0f, -this->m_height / 2.0f, 0.0f };
    const glm::vec3 eye { position.x, -position.y, 0.0f };
    glm::mat4 view = glm::scale (glm::mat4 (1.0f), { zoom, zoom, 1.0f });
    view = glm::translate (view, -centre);
    view = glm::rotate (view, angle, glm::vec3 (0.0f, 0.0f, 1.0f));
    view = glm::translate (view, centre - eye);

    // the eye translation stays next to the look-at it cancels
    this->m_projection = glm::translate (this->m_canvasProjection, -this->getEye ()) * view
	* glm::translate (glm::mat4 (1.0f), this->getEye ());
}
