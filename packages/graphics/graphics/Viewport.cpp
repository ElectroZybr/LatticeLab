#include "Viewport.hpp"

#include <array>
#include <span>

Viewport::Viewport(Scene& scene)
    : scene_(scene), device_(scene.layout().device()),
      uniform_(device_, {.size = sizeof(CameraUniform),
                         .usage = Wgpu::BufferUsage::Uniform | Wgpu::BufferUsage::CopyDestination,
                         .label = "viewport/camera"}) {
    bindGroup();
}

void Viewport::bindGroup() {
    lightBufferVersion_ = scene_.lightBufferVersion();
    const std::array bindings{
        Wgpu::Binding{.binding = 0, .buffer = &uniform_, .size = sizeof(CameraUniform)},
        Wgpu::Binding{.binding = 1, .buffer = &scene_.lightBuffer()},
    };
    group_.reset();
    group_ = std::make_unique<Wgpu::BindingSet>(device_, scene_.layout().camera(), bindings);
}

void Viewport::render(RenderPass& pass, glm::uvec2 surfaceSize) {
    Rect rect{};
    if (!camera_ || !resolveRect(surfaceSize, rect)) return;

    const float aspect = float(rect.width) / float(rect.height);
    const CameraUniform camera{
        .viewProjection = camera_->viewProjection(aspect),
        .view = camera_->viewMatrix(),
        .projection = camera_->projectionMatrix(aspect),
        .position = glm::vec4(camera_->transform().position, 1.0f),
        .viewport = glm::vec4(float(rect.width), float(rect.height), 0.0f, 0.0f),
    };
    device_.writeBuffer(uniform_, 0, std::as_bytes(std::span(&camera, 1)));
    scene_.uploadLights();
    if (scene_.lightBufferVersion() != lightBufferVersion_) bindGroup();

    pass.setViewport(rect);
    pass.setScissor(rect);
    const ViewState state{.rect = rect, .camera = camera, .cameraGroup = *group_};
    for (bool transparent : {false, true})
        for (SceneObject* object : scene_.objects())
            if (object->transparent() == transparent) object->render(pass, state);
}
