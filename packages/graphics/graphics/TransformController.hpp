#pragma once

#include <glm/glm.hpp>
#include <actions/InputTargetAPI.hpp>

class Camera;
class ViewportArea;

/// Updates a camera from accumulated input once per frame. The input is common to all
/// controllers (exported once as runtime params); each one interprets what it needs.
/// One controller serves a scene: it moves the camera of the viewport under the cursor.
/// A controller receives keybinds while it is the input target.
class TransformController : public InputTargetAPI {
public:
    virtual ~TransformController() = default;

    /// The camera to move and the area it is seen in (null: none); a new camera restarts the controller on it.
    void attach(Camera* camera, ViewportArea* area) {
        area_ = area;
        if (camera == camera_) return;
        camera_ = camera;
        if (camera_) attached();
    }

    virtual void update() {}

    float rotationSpeed = 1.5f; // multiplier of turning by the mouse
    glm::vec3 move{};
    glm::vec2 look{}, pan{};
    float zoom = 0.0f;

protected:
    /// Called with a new camera: the controller takes up its state from it.
    virtual void attached() {}

    Camera* camera_ = nullptr;
    ViewportArea* area_ = nullptr;
};
