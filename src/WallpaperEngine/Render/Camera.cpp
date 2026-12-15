#include <algorithm>
#include <cmath>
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

std::pair<glm::mat4, glm::vec3> Camera::getFlat () const {
    // the flat camera's own eye is at z 0, level with the layers: ComputeParticleTrailTangents' cross (eyeDirection,
    // velocity) would then be z only and the ribbon invisible, so the eye stands 1000 in front
    return { this->m_projection * this->m_lookat, glm::vec3 (this->m_viewPosition.x, -this->m_viewPosition.y, 1000.0f) };
}

std::pair<glm::mat4, glm::vec3> Camera::getOverridePerspective () const {
    // WE (decompile, session 32): an orthographic scene gives flags-4 systems general.perspectiveoverridefov
    // (default 95), not the scene fov; near 5, far max(15000, eye distance + 1000). At the old 50 the
    // eye sat 2.3x further back on 1444077782 and its perspective rain lost WE's few huge near streaks
    float fov = glm::radians (this->getPerspectiveOverrideFov ());

    // the eye sits where the z = 0 plane fills the view exactly as the orthographic layers do, so a
    // particle at depth 0 lands where a 2D object at the same origin would. At the old fixed 1000 a
    // 3072-high scene showed only +-466 units: 3103969893's stock snowperspective (WE: a clump of
    // small flakes mid-frame) drew big flakes over the whole screen, and 3366554210's off-centre
    // snow was pushed off screen
    // WE takes the half height from the zoomed projection, so zooming in moves the eye closer
    const float distance = (this->m_height / 2.0f) / this->m_zoom / std::tan (fov / 2.0f);
    const float nearz = 5.0f;
    const float farz = std::max (15000.0f, distance + 1000.0f);

    glm::mat4 perspectiveProj = glm::perspective (fov, this->m_width / this->m_height, nearz, farz);
    glm::mat4 perspectiveView = glm::lookAt (
	glm::vec3 (0.0f, 0.0f, distance), glm::vec3 (0.0f, 0.0f, 0.0f), glm::vec3 (0.0f, 1.0f, 0.0f)
    );

    // the camera object's turn is about the canvas corner, as in Camera::setView
    const glm::vec3 centre { this->m_width / 2.0f, -this->m_height / 2.0f, 0.0f };
    glm::mat4 move = glm::translate (glm::mat4 (1.0f), -centre);
    move = glm::rotate (move, this->m_viewAngle, glm::vec3 (0.0f, 0.0f, 1.0f));
    move = glm::translate (move, centre - glm::vec3 (this->m_viewPosition.x, -this->m_viewPosition.y, 0.0f));

    return { perspectiveProj * perspectiveView * move,
	     glm::vec3 (glm::inverse (move) * glm::vec4 (0.0f, 0.0f, distance, 1.0f)) };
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
    this->m_worldViewForward = { 0.0f, 0.0f, -1.0f };
    this->m_worldViewRight = { 1.0f, 0.0f, 0.0f };
    this->m_worldViewUp = { 0.0f, 1.0f, 0.0f };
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
    this->m_worldViewRight = { view[0][0], view[1][0], view[2][0] };
    this->m_worldViewUp = { view[0][1], view[1][1], view[2][1] };
    this->m_worldViewForward = { -view[0][2], -view[1][2], -view[2][2] };
    this->m_projection = this->m_worldViewProjection * flip;
}

void Camera::setView (const glm::vec2& position, const float angle, const float zoom) {
    if (position == this->m_viewPosition && angle == this->m_viewAngle && zoom == this->m_zoom) {
	return;
    }

    this->m_viewPosition = position;
    this->m_viewAngle = angle;
    this->m_zoom = zoom;

    const float c = std::cos (angle);
    const float s = std::sin (angle);
    this->m_worldViewForward = { 0.0f, 0.0f, -1.0f };
    this->m_worldViewRight = { c, s, 0.0f };
    this->m_worldViewUp = { -s, c, 0.0f };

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
