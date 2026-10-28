#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <stddata/Columns.hpp>
#include <transfer/Input.hpp>

#include <graphics/Material.hpp>
#include <graphics/SceneObject.hpp>
#include <graphics/renderers/SphereRenderer.hpp>

/// Spheres of elements published as blocks of columns: a row per sphere, and optionally a
/// table the rows index (kinds). Which columns give center, kind, radius and color is set
/// by name (bind); the material and the renderer are assigned. The object knows columns,
/// not models, and not how spheres are drawn; without a renderer nothing is drawn.
class Spheres final : public SceneObject {
public:
    enum class Value { X, Y, Z, Kind, Radius, Color };

    Spheres(Transfer::Input& elements, std::vector<StdData::ColumnInfo> elementColumns,
            Transfer::Input* table = nullptr, std::vector<StdData::ColumnInfo> tableColumns = {});

    /// Where each value comes from, as bound: "" — none, "name" — a column of the elements,
    /// "table.name" — a column of the table, by the row the kind gives.
    std::string x = "x", y = "y", z = "z", kind, radius, color;

    /// Binds `value` to `spec`; returns why it does not resolve, the binding stays then.
    std::optional<std::string> bind(Value value, const std::string& spec);

    float& radiusScale() noexcept { return look_.scale.x; }

    /// The material is read at every render: its edits show at once.
    void setMaterial(const Material* material) { material_ = material; }
    void setRenderer(SphereRenderer* renderer);
    SphereRenderer* renderer() const noexcept { return renderer_; }

    void render(RenderPass& pass, const ViewState& view) override;

    /// Instances drawn by the last render.
    size_t count() const noexcept { return count_; }

private:
    Transfer::Input& elements_;
    Transfer::Input* table_;
    std::vector<StdData::ColumnInfo> elementColumns_, tableColumns_;
    SphereLook look_;
    const Material* material_ = nullptr;
    SphereRenderer* renderer_ = nullptr;
    std::unique_ptr<SphereRenderer::Binding> binding_;
    size_t count_ = 0;
};
