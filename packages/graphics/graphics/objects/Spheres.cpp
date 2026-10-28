#include "Spheres.hpp"

#include <Lattice/tools/Exception.hpp>

namespace {

StdData::ColumnType typeOf(Spheres::Value value) {
    switch (value) {
    case Spheres::Value::Kind: return StdData::ColumnType::U32;
    case Spheres::Value::Color: return StdData::ColumnType::Color;
    default: return StdData::ColumnType::F32;
    }
}

}

Spheres::Spheres(Transfer::Input& elements, std::vector<StdData::ColumnInfo> elementColumns, Transfer::Input* table,
                 std::vector<StdData::ColumnInfo> tableColumns)
    : elements_(elements), table_(table), elementColumns_(std::move(elementColumns)),
      tableColumns_(std::move(tableColumns)) {
    for (const auto& [value, spec] : {std::pair{Value::X, "x"}, std::pair{Value::Y, "y"}, std::pair{Value::Z, "z"}})
        if (const auto error = bind(value, spec)) throw Lattice::Exception<Spheres>("{}", *error);
}

std::optional<std::string> Spheres::bind(Value value, const std::string& spec) {
    try {
        const auto attribute = resolveAttribute(
            spec, {elementColumns_, table_ ? std::span(tableColumns_) : std::span<StdData::ColumnInfo>()},
            typeOf(value));
        if (value == Value::Kind && attribute.source == Attribute::Table)
            return "the kind is a column of the elements, not of the table";
        Attribute* targets[] = {&look_.x, &look_.y, &look_.z, &look_.kind, &look_.radius, &look_.color};
        std::string* specs[] = {&x, &y, &z, &kind, &radius, &color};
        *targets[size_t(value)] = attribute;
        *specs[size_t(value)] = spec;
        return std::nullopt;
    } catch (const Lattice::ExceptionBase& error) { return std::string(error.what()); }
}

void Spheres::setRenderer(SphereRenderer* renderer) {
    if (renderer == renderer_) return;
    renderer_ = renderer;
    binding_.reset();
}

void Spheres::render(RenderPass& pass, const ViewState& view) {
    look_.material = material_ ? *material_ : Material{};
    count_ = renderer_ ? renderer_->draw(pass, view, {elements_, elementColumns_.size(), table_, look_}, binding_) : 0;
}
