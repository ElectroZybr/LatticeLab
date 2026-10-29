#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <array>

#include <data/Columns.hpp>
#include <data/Table.hpp>
#include <transfer/Input.hpp>

#include <graphics/Material.hpp>
#include <graphics/SceneObject.hpp>
#include <graphics/renderers/SphereRenderer.hpp>

/// Spheres of elements published as versions of a table — a row per sphere, its columns
/// through a view (`elementView`, the projection the input moves) — and optionally a table
/// the rows index (kinds), a block of columns. Which columns give center, kind, radius and color is set
/// by name (bind); the material and the renderer are assigned. The object knows columns,
/// not models, and not how spheres are drawn; without a renderer nothing is drawn.
class Spheres final : public SceneObject {
public:
    enum class Value { X, Y, Z, Kind, Radius, Color };

    Spheres(Transfer::Input& elements, std::vector<Data::ColumnInfo> elementColumns, Data::Table::View elementView,
            Transfer::Input* table = nullptr, std::vector<Data::ColumnInfo> tableColumns = {});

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
    std::vector<Data::ColumnInfo> elementColumns_, tableColumns_;
    Data::Table::View view_;
    std::array<Attribute, 6> bound_{};       // as resolved: columns of the elements by position
    std::optional<Transfer::Layout> mapped_; // the layout the look's element columns address
    size_t capacity_ = 0;
    SphereLook look_;
    const Material* material_ = nullptr;
    SphereRenderer* renderer_ = nullptr;
    std::unique_ptr<SphereRenderer::Binding> binding_;
    size_t count_ = 0;
};
