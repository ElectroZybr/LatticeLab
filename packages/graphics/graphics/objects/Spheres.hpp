#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <data/Input.hpp>
#include <data/Publication.hpp>

#include <graphics/Material.hpp>
#include <graphics/SceneObject.hpp>
#include <graphics/renderers/SphereRenderer.hpp>

/// Spheres of elements published in parts — a row per sphere in one or two fields of each part
/// (positions and the kind), drawn part by part — and optionally a field of the table the rows
/// index (kinds). Which columns give center, kind, radius and color is set by name (bind); the
/// material and the renderer are assigned. The object knows columns, not models, and not how
/// spheres are drawn; without a renderer nothing is drawn.
class Spheres final : public SceneObject {
public:
    enum class Value { X, Y, Z, Kind, Radius, Color };

    /// The inputs of the fields of a part: the same fields, in the same order, in every part.
    using Part = std::vector<Data::FieldInput*>;

    explicit Spheres(std::vector<Part> parts, Data::FieldInput* table = nullptr);
    Spheres(Data::PublishedSource& source, Transfer::DomainAPI& memory);
    ~Spheres() override { close(); }

    void close();
    bool idle() const;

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
    void init();

    std::vector<std::unique_ptr<Data::FieldInput>> ownedInputs_;
    std::vector<Part> parts_;
    Data::FieldInput* table_;
    std::vector<ColumnInfo> elementColumns_, tableColumns_;
    std::array<Attribute, 6> bound_{}; // as resolved: by position among the columns
    SphereLook look_;                  // shared by the parts; each draws with its own copy
    std::vector<SphereLook> looks_;
    const Material* material_ = nullptr;
    SphereRenderer* renderer_ = nullptr;
    std::vector<std::unique_ptr<SphereRenderer::Binding>> bindings_;
    size_t count_ = 0;
};
