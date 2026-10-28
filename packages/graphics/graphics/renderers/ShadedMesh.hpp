#pragma once

#include <array>
#include <filesystem>
#include <memory>

#include <wgpu/Resources.hpp>

#include <graphics/RenderLayout.hpp>
#include <graphics/RenderPipeline.hpp>

#include "MeshRenderer.hpp"

/// Meshes as lit triangles with CAD edge lines (shaders/Mesh.wgsl): faces, hidden and
/// visible edges, wireframe, transparency. The shader and each pipeline variant are built
/// on first use: a renderer nothing draws with costs no program.
class ShadedMesh final : public MeshRenderer {
public:
    explicit ShadedMesh(RenderLayout& layout, const std::filesystem::path& shader = {});
    ~ShadedMesh() override;

    void draw(RenderPass& pass, const ViewState& view, GpuMesh& mesh, const Material& material, const MeshStyle& style,
              const glm::mat4& model, std::unique_ptr<Binding>& binding) override;

private:
    enum class Lines { Visible, Hidden, Always };
    struct Group;
    struct Program;
    Program& program();
    RenderPipeline& faces(bool blend, bool cullBack);
    RenderPipeline& lines(Lines kind);

    RenderLayout& layout_;
    Wgpu::Device& device_;
    std::filesystem::path shader_;
    std::unique_ptr<Program> program_;
    std::array<std::unique_ptr<RenderPipeline>, 4> faces_;
    std::array<std::unique_ptr<RenderPipeline>, 3> lines_;
};
