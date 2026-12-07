#pragma once

#include <array>
#include <filesystem>
#include <memory>

#include <wgpu/Resources.hpp>

#include <graphics/RenderLayout.hpp>
#include <graphics/RenderPipeline.hpp>

#include "MeshRenderer.hpp"

/// Meshes as lit triangles with CAD edge lines (shaders/Mesh.wgsl): surface, visible and hidden edges, triangles,
/// transparency and x-ray. The shader and each pipeline variant are built
/// on first use: a renderer nothing draws with costs no program.
class ShadedMesh final : public MeshRenderer {
public:
    explicit ShadedMesh(RenderLayout& layout, const std::filesystem::path& shader = {});
    ~ShadedMesh() override;

    void draw(RenderPass& pass, const ViewState& view, GpuMesh& mesh, const Material& material, const MeshStyle& style,
              const glm::mat4& model, std::unique_ptr<Binding>& binding) override;

private:
    /// Faces: opaque; transparent by the material (no depth); depth only — before x-ray and under lines without a
    /// surface; x-ray — the color of the nearest surface; only the triangles.
    enum class Faces { Opaque, Transparent, Depth, Xray, Lines };
    enum class Lines { Visible, Hidden, All };
    struct Group;
    struct Program;
    Program& program();
    RenderPipeline& faces(Faces kind, bool cullBack);
    RenderPipeline& lines(Lines kind);

    RenderLayout& layout_;
    Wgpu::Device& device_;
    std::filesystem::path shader_;
    std::unique_ptr<Program> program_;
    std::array<std::unique_ptr<RenderPipeline>, 10> faces_;
    std::array<std::unique_ptr<RenderPipeline>, 3> lines_;
};
