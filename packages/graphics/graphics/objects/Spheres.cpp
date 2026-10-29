#include "Spheres.hpp"

#include <Lattice/tools/Exception.hpp>

namespace {

Data::ColumnType typeOf(Spheres::Value value) {
    switch (value) {
    case Spheres::Value::Kind: return Data::ColumnType::U32;
    case Spheres::Value::Color: return Data::ColumnType::Color;
    default: return Data::ColumnType::F32;
    }
}

}

Spheres::Spheres(Transfer::Input& elements, Data::Table::View elementView, Transfer::Input* table,
                 std::vector<Data::ColumnInfo> tableColumns)
    : elements_(elements), table_(table), tableColumns_(std::move(tableColumns)), view_(std::move(elementView)) {
    for (const auto& column : view_.entries()) {
        const auto type = Data::columnType(column.type);
        if (!type) throw Lattice::Exception<Spheres>("column '{}' is not a 32-bit word a shader reads", column.name);
        elementColumns_.push_back({column.name, *type});
    }
    for (const auto& [value, spec] : {std::pair{Value::X, "x"}, std::pair{Value::Y, "y"}, std::pair{Value::Z, "z"}})
        if (const auto error = bind(value, spec)) throw Lattice::Exception<Spheres>("{}", *error);
}

std::optional<std::string> Spheres::bind(Value value, const std::string& spec) {
    try {
        const auto attribute = resolveAttribute(
            spec, {elementColumns_, table_ ? std::span(tableColumns_) : std::span<Data::ColumnInfo>()}, typeOf(value));
        if (value == Value::Kind && attribute.source == Attribute::Table)
            return "the kind is a column of the elements, not of the table";
        std::string* specs[] = {&x, &y, &z, &kind, &radius, &color};
        bound_[size_t(value)] = attribute;
        *specs[size_t(value)] = spec;
        mapped_.reset();
        return std::nullopt;
    } catch (const Lattice::ExceptionBase& error) { return std::string(error.what()); }
}

void Spheres::setRenderer(SphereRenderer* renderer) {
    if (renderer == renderer_) return;
    renderer_ = renderer;
    binding_.reset();
}

void Spheres::render(RenderPass& pass, const ViewState& view) {
    // The columns of the elements move with the layout of their version: offsets per layout.
    if (const auto latest = elements_.latest()) {
        const auto layout = latest->storage().layout();
        if (mapped_ != layout) {
            Attribute* targets[] = {&look_.x, &look_.y, &look_.z, &look_.kind, &look_.radius, &look_.color};
            for (size_t i = 0; i < bound_.size(); ++i) {
                *targets[i] = bound_[i];
                if (bound_[i].source == Attribute::Element)
                    targets[i]->column = uint32_t(view_.offset(bound_[i].column, layout) / 4);
            }
            capacity_ = view_.capacity(layout);
            mapped_ = layout;
        }
    }
    look_.material = material_ ? *material_ : Material{};
    count_ = renderer_ ? renderer_->draw(pass, view, {elements_, capacity_, table_, look_}, binding_) : 0;
}
