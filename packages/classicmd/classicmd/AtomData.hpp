#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <lattice-tools/Color.hpp>
#include <lattice-tools/Exception.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "Atoms.hpp"

namespace ClassicMD {

struct Element {
    using type = std::array<char, 8>;
    static constexpr std::string_view name = "Element";
};

struct Mass { using type = float; };
struct Valence { using type = uint8_t; };

/// How an element is usually drawn: its color and radius (config/Atoms/VisualData.tsv).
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
    }

    const std::vector<Entry>& entries() const noexcept { return entries_; }
    uint64_t stamp() const noexcept { return stamp_; }
    size_t size() const noexcept { return entries_.size(); }
    size_t rows() const noexcept { return entries_.size(); }
    size_t columns() const noexcept { return 5; }

    Data::Table& table() noexcept { return table_; }
    const Data::Table& table() const noexcept { return table_; }

    void resize(size_t n) {
        entries_.resize(n);
        ++stamp_;
        publish();
    }

    const std::string& elementText(size_t row) const { return entries_.at(row).element; }

    std::optional<size_t> findRow(std::string_view key) const noexcept {
        for (size_t i = 0; i < entries_.size(); ++i)
            if (entries_[i].element == key) return i;
        return std::nullopt;
    }

    size_t addRow(std::string_view key) {
        if (findRow(key)) throw Lattice::Exception<AtomData>("element '{}' already exists", key);
        if (key.size() >= 8) throw Lattice::Exception<AtomData>("'{}' is longer than 7 characters", key);
        const size_t row = entries_.size();
        entries_.push_back(Entry{.element = std::string(key)});
        ++stamp_;
        publish();
        return row;
    }

    size_t requireRow(std::string_view key) const {
        if (const auto row = findRow(key)) return *row;
        throw Lattice::Exception<AtomData>("unknown element '{}'", key);
    }

    void setElement(size_t row, const std::string& value) {
        if (row >= entries_.size()) throw std::out_of_range("AtomData row out of range");
        if (value.size() >= 8) throw Lattice::Exception<AtomData>("'{}' is longer than 7 characters", value);
        if (const auto existing = findRow(value); existing && *existing != row)
            throw Lattice::Exception<AtomData>("element '{}' already exists", value);
        entries_[row].element = value;
        ++stamp_;
        publish();
    }
    void setMass(size_t row, float value) {
        entries_.at(row).mass = value;
        ++stamp_;
        publish();
    }
    void setValence(size_t row, uint8_t value) {
        entries_.at(row).valence = value;
        ++stamp_;
        publish();
    }
    void setColor(size_t row, Lattice::Rgba8 value) {
        entries_.at(row).color = value;
        ++stamp_;
        publish();
    }
    void setRadius(size_t row, float value) {
        entries_.at(row).radius = value;
        ++stamp_;
        publish();
    }

    template<class Tag>
    auto at(size_t row) const {
        const auto& e = entries_.at(row);
        if constexpr (std::is_same_v<Tag, Element>) {
            std::array<char, 8> out{};
            const size_t n = std::min<size_t>(e.element.size(), 7);
            std::memcpy(out.data(), e.element.data(), n);
            return out;
        } else if constexpr (std::is_same_v<Tag, Mass>)
            return e.mass;
        else if constexpr (std::is_same_v<Tag, Valence>)
            return e.valence;
        else if constexpr (std::is_same_v<Tag, Color>)
            return e.color;
        else if constexpr (std::is_same_v<Tag, Radius>)
            return e.radius;
    }

    template<class Tag, class V>
    void set(size_t row, const V& value) {
        if constexpr (std::is_same_v<Tag, Element>) {
            if constexpr (std::is_same_v<std::decay_t<V>, std::array<char, 8>>) {
                size_t len = 0;
                while (len < 8 && value[len] != '\0') ++len;
                setElement(row, std::string(value.data(), len));
            } else {
                setElement(row, std::string(value));
            }
        } else if constexpr (std::is_same_v<Tag, Mass>)
            setMass(row, value);
        else if constexpr (std::is_same_v<Tag, Valence>)
            setValence(row, value);
        else if constexpr (std::is_same_v<Tag, Color>)
            setColor(row, value);
        else if constexpr (std::is_same_v<Tag, Radius>)
            setRadius(row, value);
    }

private:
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
            const size_t n = std::min<size_t>(entries_[i].element.size(), 7);
            std::memcpy(name.data(), entries_[i].element.data(), n);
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
    std::vector<Entry> entries_;
    uint64_t stamp_ = 1;
};

} // namespace ClassicMD