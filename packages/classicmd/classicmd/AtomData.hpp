#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <lattice-tools/Color.hpp>
#include <lattice-tools/Exception.hpp>

namespace ClassicMD {

struct Element {
    using type = std::array<char, 8>;
    static constexpr std::string_view name = "Element";
};
struct Mass { using type = float; };
struct Valence { using type = uint8_t; };
struct Color {
    using type = Lattice::Rgba8;
    static constexpr std::string_view name = "Color";
};
struct Radius {
    using type = float;
    static constexpr std::string_view name = "Radius";
};

/// The properties of an element: the columns of one field, a row per element.
struct ElementRow { using Columns = std::tuple<Element, Mass, Valence, Color, Radius>; };

/// Plain C++ element reference store that publishes a 1-part `Data::Table` for simulation/render.
class AtomData final {
public:
    struct Entry {
        std::string element;
        float mass = 0.0f;
        uint8_t valence = 0;
        Lattice::Rgba8 color{};
        float radius = 0.0f;
    };

    explicit AtomData(Transfer::DomainAPI& memory) : memory_(memory), table_({.parts = 1, .capacity = 16}) {
        table_.add<ElementRow>();
        source_ = &table_.field<ElementRow>(0).source();
    }

    const std::vector<Entry>& entries() const noexcept { return entries_; }
    Data::Table& table() noexcept { return table_; }
    const Data::Table& table() const noexcept { return table_; }

    uint64_t stamp() const noexcept {
        if (const auto s = source_->latest()) return (s->stamp().version.epoch << 32) + s->stamp().version.revision + 1;
        return 1;
    }

    std::optional<size_t> findRow(std::string_view key) const noexcept {
        for (size_t i = 0; i < entries_.size(); ++i)
            if (entries_[i].element == key) return i;
        return std::nullopt;
    }

    void resize(size_t n) {
        entries_.resize(n);
        publish();
    }

    size_t addRow(std::string_view key) {
        validateElement(key, entries_.size());
        const size_t row = entries_.size();
        entries_.push_back(Entry{.element = std::string(key)});
        publish();
        return row;
    }

    void setElement(size_t row, const std::string& value) {
        if (row >= entries_.size()) throw std::out_of_range("AtomData row out of range");
        validateElement(value, row);
        entries_[row].element = value;
        publish();
    }

    template<class V>
    void set(size_t row, V Entry::* member, const V& value) {
        entries_.at(row).*member = value;
        publish();
    }

private:
    void validateElement(std::string_view value, size_t skipRow) const {
        if (value.size() >= 8) throw Lattice::Exception<AtomData>("'{}' is longer than 7 characters", value);
        if (const auto existing = findRow(value); existing && *existing != skipRow)
            throw Lattice::Exception<AtomData>("element '{}' already exists", value);
    }

    void publish() {
        if (entries_.size() > table_.capacity())
            Data::Cpu::grow(table_, std::max(entries_.size(), table_.capacity() * 2), memory_);
        table_.setRows(0, entries_.size());
        auto& versions = table_.field<ElementRow>(0);
        auto write = versions.write(memory_);
        if (!write) throw Lattice::Exception<AtomData>("no free buffer to publish AtomData");
        auto view = Data::Cpu::write<ElementRow>(*write, entries_.size());
        auto elCol = view.column<Element>();
        auto massCol = view.column<Mass>();
        auto valCol = view.column<Valence>();
        auto colCol = view.column<Color>();
        auto radCol = view.column<Radius>();
        for (size_t i = 0; i < entries_.size(); ++i) {
            std::array<char, 8> name{};
            std::memcpy(name.data(), entries_[i].element.data(), std::min<size_t>(entries_[i].element.size(), 7));
            elCol[i] = name;
            massCol[i] = entries_[i].mass;
            valCol[i] = entries_[i].valence;
            colCol[i] = entries_[i].color;
            radCol[i] = entries_[i].radius;
        }
        versions.publish(std::move(*write));
    }

    Transfer::DomainAPI& memory_;
    Data::Table table_;
    const Transfer::SourceAPI* source_ = nullptr;
    std::vector<Entry> entries_;
};

} // namespace ClassicMD
