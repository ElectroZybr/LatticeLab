#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <lattice-tools/Color.hpp>
#include <lattice-tools/Exception.hpp>
#include <particledynamics/Fields.hpp>

namespace ClassicMD {

struct Element {
    using type = std::array<char, 8>;
    static constexpr std::string_view name = "Element";
};
struct Valence { using type = uint8_t; };
struct Color {
    using type = Lattice::Rgba8;
    static constexpr std::string_view name = "Color";
};
struct Radius {
    using type = float;
    static constexpr std::string_view name = "Radius";
};

/// Независимые поля справочника элементов по доменам: правка визуала не будит физику,
/// правка массы будит только `SyncInvMass`, правка LJ — только `MixLj`.
struct ElementMeta { using Columns = std::tuple<Element, Valence>; };
struct ElementVisual { using Columns = std::tuple<Color, Radius>; };

/// Plain C++ element reference store that publishes a 1-part `Data::Table` with domain-split fields.
class AtomData final {
public:
    struct Entry {
        std::string element;
        float mass = 0.0f;
        uint8_t valence = 0;
        float ljA0 = 0.0f;
        float ljEps = 0.0f;
        Lattice::Rgba8 color{};
        float radius = 0.0f;
    };

    explicit AtomData(Transfer::DomainAPI& memory) : memory_(memory), table_({.parts = 1, .capacity = 128}) {
        table_.add<ElementMeta>();
        table_.add<ElementMass>();
        table_.add<ElementLj>();
        table_.add<ElementVisual>();
        publishAll();
    }

    const std::vector<Entry>& entries() const noexcept { return entries_; }
    Data::Table& table() noexcept { return table_; }
    const Data::Table& table() const noexcept { return table_; }
    uint64_t stamp() const noexcept { return stamp_.load(std::memory_order_acquire); }

    std::optional<size_t> findRow(std::string_view key) const noexcept {
        for (size_t i = 0; i < entries_.size(); ++i)
            if (entries_[i].element == key) return i;
        return std::nullopt;
    }

    void resize(size_t n) {
        entries_.resize(n);
        publishAll();
    }

    size_t addRow(std::string_view key) {
        validateElement(key, entries_.size());
        const size_t row = entries_.size();
        entries_.push_back(Entry{.element = std::string(key)});
        publishAll();
        return row;
    }

    void setElement(size_t row, const std::string& value) {
        if (row >= entries_.size()) throw std::out_of_range("AtomData row out of range");
        validateElement(value, row);
        entries_[row].element = value;
        publishMeta();
    }

    template<class V>
    void set(size_t row, V Entry::* member, const V& value) {
        entries_.at(row).*member = value;
        if constexpr (std::is_same_v<V, float>) {
            if (member == &Entry::mass)
                publishMass();
            else if (member == &Entry::ljA0 || member == &Entry::ljEps)
                publishLj();
            else
                publishVisual();
        } else if constexpr (std::is_same_v<V, uint8_t>) {
            publishMeta();
        } else if constexpr (std::is_same_v<V, Lattice::Rgba8>) {
            publishVisual();
        } else {
            publishAll();
        }
    }

private:
    void validateElement(std::string_view value, size_t skipRow) const {
        if (value.size() >= 8) throw Lattice::Exception<AtomData>("'{}' is longer than 7 characters", value);
        if (const auto existing = findRow(value); existing && *existing != skipRow)
            throw Lattice::Exception<AtomData>("element '{}' already exists", value);
    }

    template<class Field, class Fill>
    void publishField(Fill&& fill) {
        auto& versions = table_.field<Field>(0);
        auto write = versions.write(memory_);
        if (!write) {
            auto limits = versions.limits();
            if (limits.buffers < 8) {
                ++limits.buffers;
                versions.setLimits(limits);
                write = versions.write(memory_);
            }
        }
        if (!write) throw Lattice::Exception<AtomData>("no free buffer to publish AtomData");
        fill(Data::Cpu::write<Field>(*write, entries_.size()));
        versions.publish(std::move(*write));
        stamp_.fetch_add(1, std::memory_order_release);
    }

    void publishMeta() {
        publishField<ElementMeta>([&](auto view) {
            auto elCol = view.template column<Element>();
            auto valCol = view.template column<Valence>();
            for (size_t i = 0; i < entries_.size(); ++i) {
                std::array<char, 8> name{};
                std::memcpy(name.data(), entries_[i].element.data(), std::min<size_t>(entries_[i].element.size(), 7));
                elCol[i] = name;
                valCol[i] = entries_[i].valence;
            }
        });
    }

    void publishMass() {
        publishField<ElementMass>([&](auto view) {
            auto massCol = view.column();
            for (size_t i = 0; i < entries_.size(); ++i) massCol[i] = entries_[i].mass;
        });
    }

    void publishLj() {
        publishField<ElementLj>([&](auto view) {
            auto sigmaCol = view.template column<ElementLj::Sigma>();
            auto epsCol = view.template column<ElementLj::Epsilon>();
            for (size_t i = 0; i < entries_.size(); ++i) {
                sigmaCol[i] = entries_[i].ljA0;
                epsCol[i] = entries_[i].ljEps;
            }
        });
    }

    void publishVisual() {
        publishField<ElementVisual>([&](auto view) {
            auto colCol = view.template column<Color>();
            auto radCol = view.template column<Radius>();
            for (size_t i = 0; i < entries_.size(); ++i) {
                colCol[i] = entries_[i].color;
                radCol[i] = entries_[i].radius;
            }
        });
    }

    void publishAll() {
        if (entries_.size() > table_.capacity())
            Data::Cpu::grow(table_, std::max(entries_.size(), table_.capacity() * 2), memory_);
        table_.setRows(0, entries_.size());
        publishMeta();
        publishMass();
        publishLj();
        publishVisual();
    }

    Transfer::DomainAPI& memory_;
    Data::Table table_;
    std::atomic<uint64_t> stamp_{1};
    std::vector<Entry> entries_;
};

} // namespace ClassicMD
