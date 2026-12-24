#include "Spheres.hpp"

#include <algorithm>

#include <lattice-tools/Exception.hpp>

namespace {

ColumnType typeOf(Spheres::Value value) {
    switch (value) {
    case Spheres::Value::Kind: return ColumnType::U32;
    case Spheres::Value::Color: return ColumnType::Color;
    default: return ColumnType::F32;
    }
}

}

Spheres::Spheres(std::vector<Part> parts, Data::FieldInput* table) : parts_(std::move(parts)), table_(table) { init(); }

Spheres::Spheres(Data::PublishedSource& source, Transfer::DomainAPI& memory) : table_(nullptr) {
    auto& published = source.publication();
    parts_.resize(published.table().count());
    ownedInputs_.reserve(parts_.size() * published.fields().size() + (source.lookup() ? 1u : 0u));
    for (size_t part = 0; part < parts_.size(); ++part) {
        for (const auto field : published.fields()) {
            auto in = std::make_unique<Data::FieldInput>(published, field, part, memory);
            parts_[part].push_back(in.get());
            ownedInputs_.push_back(std::move(in));
        }
    }
    if (auto* table = source.lookup(); table && !table->fields().empty()) {
        Data::Table::FieldId chosen = table->fields().front();
        for (const auto fid : table->fields()) {
            const auto& cols = table->schema(fid).columns;
            const bool hasVisual = std::ranges::any_of(
                cols, [](const Data::ColumnSchema& c) { return c.name == "Color" || c.name == "Radius"; });
            if (hasVisual) {
                chosen = fid;
                break;
            }
        }
        auto in = std::make_unique<Data::FieldInput>(*table, chosen, 0, memory);
        table_ = in.get();
        ownedInputs_.push_back(std::move(in));
    }
    init();
}

void Spheres::init() {
    tableColumns_ = table_ ? shaderColumns(table_->schema()) : std::vector<ColumnInfo>{};
    looks_.resize(parts_.size());
    bindings_.resize(parts_.size());
    if (parts_.empty() || parts_.front().empty() || parts_.front().size() > 2)
        throw Lattice::Exception<Spheres>("elements are one or two fields of at least one part");
    for (uint32_t field = 0; field < parts_.front().size(); ++field) {
        const auto columns = shaderColumns(parts_.front()[field]->schema(), field);
        elementColumns_.insert(elementColumns_.end(), columns.begin(), columns.end());
    }
    for (const auto& [value, spec] : {std::pair{Value::X, "x"}, std::pair{Value::Y, "y"}, std::pair{Value::Z, "z"}})
        if (const auto error = bind(value, spec)) throw Lattice::Exception<Spheres>("{}", *error);
}

void Spheres::close() {
    for (auto& binding : bindings_) binding.reset();
    for (auto& input : ownedInputs_) input->close();
}

bool Spheres::idle() const {
    for (const auto& input : ownedInputs_)
        if (!input->idle()) return false;
    return true;
}

std::optional<std::string> Spheres::bind(Value value, const std::string& spec) {
    try {
        const auto attribute = resolveAttribute(
            spec, {elementColumns_, table_ ? std::span(tableColumns_) : std::span<ColumnInfo>()}, typeOf(value));
        if (value == Value::Kind && attribute.source == Attribute::Table)
            return "the kind is a column of the elements, not of the table";
        std::string* specs[] = {&x, &y, &z, &kind, &radius, &color};
        bound_[size_t(value)] = attribute;
        *specs[size_t(value)] = spec;
        return std::nullopt;
    } catch (const Lattice::ExceptionBase& error) { return std::string(error.what()); }
}

void Spheres::setRenderer(SphereRenderer* renderer) {
    if (renderer == renderer_) return;
    renderer_ = renderer;
    for (auto& binding : bindings_) binding.reset();
}

void Spheres::render(RenderPass& pass, const ViewState& view) {
    count_ = 0;
    const auto table = table_ ? table_->read() : std::nullopt;
    if ((table_ && !table) || !renderer_) return;
    for (size_t part = 0; part < parts_.size(); ++part) {
        std::vector<Data::FieldInput::Version> fields;
        for (auto* input : parts_[part])
            if (auto version = input->read()) fields.push_back(std::move(*version));
        if (fields.size() != parts_[part].size()) continue;
        // Columns lie where the layout of each version puts them, the rows in its header.
        auto& look = looks_[part];
        look = look_;
        Attribute* targets[] = {&look.x, &look.y, &look.z, &look.kind, &look.radius, &look.color};
        for (size_t i = 0; i < bound_.size(); ++i) {
            *targets[i] = bound_[i];
            if (bound_[i].source == Attribute::Element) {
                const auto& column = elementColumns_[bound_[i].column];
                targets[i]->column = uint32_t(fields[column.field].offset(column.index) / 4);
                targets[i]->field = column.field;
            }
            if (bound_[i].source == Attribute::Table)
                targets[i]->column = uint32_t(table->offset(tableColumns_[bound_[i].column].index) / 4);
        }
        look.rows = {uint32_t(fields[0].header() / 4), table ? uint32_t(table->header() / 4) : 0u, 0u, 0u};
        look.material = material_ ? *material_ : Material{};
        count_ += renderer_->draw(pass, view,
                                  {fields[0].lease(), fields.size() > 1 ? fields[1].lease() : nullptr,
                                   fields[0].capacity(), table ? table->lease() : nullptr, look},
                                  bindings_[part]);
    }
}
