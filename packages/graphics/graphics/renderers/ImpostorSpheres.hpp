#pragma once

#include <filesystem>
#include <memory>

#include <wgpu/Resources.hpp>

#include <graphics/RenderLayout.hpp>
#include <graphics/RenderPipeline.hpp>

#include "SphereRenderer.hpp"

/// Spheres as lit camera-facing impostors with true depth (`frag_depth`): one quad per
/// row, centers and kinds read in the vertex shader, lit by the window's lighting model.
/// The shader is shaders/spheres3d.wgsl or the file given; it and the pipeline are built
/// on the first draw and again for a new lighting model.
class ImpostorSpheres final : public SphereRenderer {
public:
    explicit ImpostorSpheres(RenderLayout& layout, const std::filesystem::path& shader = {});
    ~ImpostorSpheres() override;

    size_t draw(RenderPass& pass, const ViewState& view, const SphereData& data,
                std::unique_ptr<Binding>& binding) override;

private:
    struct Group;
    struct Program;
    Program& program();

    RenderLayout& layout_;
    std::filesystem::path shader_;
    std::unique_ptr<Program> program_;
};
