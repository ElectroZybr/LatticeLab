#pragma once

#include <algorithm>
#include <cstring>
#include <transfer/Types.hpp>

#include <data/Schema.hpp>

namespace Geometry {

enum class MeshTopology : uint32_t { Points = 1, Lines = 2, Triangles = 3 };

/// Native-build packed format: header, aligned vertex capacity, aligned index capacity.
/// Counts/topology live in the same immutable payload as their data, never in a separate version.
template<class Vertex, class Index = uint32_t>
struct MeshFormat {
    static_assert(std::is_unsigned_v<Index> && std::is_integral_v<Index> && !std::is_same_v<Index, bool>);
    using Error = Lattice::Exception<MeshFormat>;
    struct Header {
        uint64_t magic, vertices, indices, vertexCapacity, indexCapacity, vertexOffset, indexOffset;
        uint32_t topology, format;
        bool operator==(const Header&) const = default;
    };
    static_assert(sizeof(Header) == 64);
    static constexpr uint64_t Magic = 0x446174614d657368ull;
    static constexpr size_t Alignment = std::max({alignof(Header), alignof(Vertex), alignof(Index)});

    static constexpr uint64_t schema() {
        return (Data::ArraySchema<Vertex>::schema() ^ (Data::ArraySchema<Index>::schema() * 0x100000001b3ull)) ^ Magic;
    }
    static size_t add(size_t a, size_t b) {
        if (b > std::numeric_limits<size_t>::max() - a) throw Error("mesh extent overflows address space");
        return a + b;
    }
    static size_t align(size_t bytes, size_t alignment) {
        const auto remainder = bytes % alignment;
        return remainder ? add(bytes, alignment - remainder) : bytes;
    }
    static Header header(size_t vertices, size_t indices, size_t vertexCapacity, size_t indexCapacity,
                         MeshTopology topology) {
        if (vertices > vertexCapacity || indices > indexCapacity) throw Error("mesh counts exceed its capacities");
        const auto arity = uint32_t(topology);
        if (arity < 1 || arity > 3 || indices % arity) throw Error("indices do not form complete mesh primitives");
        const auto vertexOffset = align(sizeof(Header), alignof(Vertex));
        const auto indexOffset =
            align(add(vertexOffset, Data::ArraySchema<Vertex>::bytes(vertexCapacity)), alignof(Index));
        return {Magic, vertices, indices, vertexCapacity, indexCapacity, vertexOffset, indexOffset, arity, 1};
    }
    static size_t bytes(const Header& header) {
        return add(size_t(header.indexOffset), Data::ArraySchema<Index>::bytes(size_t(header.indexCapacity)));
    }
    static Transfer::Layout layout(size_t vertices, size_t indices) {
        return {.bytes = bytes(header(0, 0, vertices, indices, MeshTopology::Triangles)),
                .alignment = Alignment,
                .schema = schema()};
    }
};

/// Borrowed CPU spans. Index validation is explicit so trusted local acquisition stays O(1).
template<class Vertex, class Index = uint32_t>
class MeshView {
    using V = std::remove_const_t<Vertex>;
    using I = std::remove_const_t<Index>;
    using Format = MeshFormat<V, I>;
    using Byte = std::conditional_t<std::is_const_v<Vertex>, const std::byte, std::byte>;
    static_assert(std::is_const_v<Vertex> == std::is_const_v<Index>);
    using Error = Lattice::Exception<MeshView>;

public:
    MeshView(std::span<Vertex> vertices, std::span<Index> indices, MeshTopology topology = MeshTopology::Triangles)
        : vertices_(vertices), indices_(indices), topology_(topology) {
        Format::header(vertices.size(), indices.size(), vertices.size(), indices.size(), topology);
    }
    static MeshView fromBytes(std::span<Byte> bytes, uint64_t schema) {
        if (schema != Format::schema() || bytes.size() < sizeof(typename Format::Header))
            throw Error("mesh schema or header size mismatch");
        typename Format::Header header;
        std::memcpy(&header, bytes.data(), sizeof(header));
        const auto canonical =
            Format::header(size_t(header.vertices), size_t(header.indices), size_t(header.vertexCapacity),
                           size_t(header.indexCapacity), MeshTopology(header.topology));
        if (header != canonical || Format::bytes(canonical) != bytes.size())
            throw Error("invalid mesh format, offsets or extent");
        const auto base = reinterpret_cast<uintptr_t>(bytes.data());
        if ((base + header.vertexOffset) % alignof(V) || (base + header.indexOffset) % alignof(I))
            throw Error("mesh arrays are not aligned");
        return {
            std::span<Vertex>{reinterpret_cast<Vertex*>(bytes.data() + header.vertexOffset), size_t(header.vertices)},
            std::span<Index>{reinterpret_cast<Index*>(bytes.data() + header.indexOffset), size_t(header.indices)},
            MeshTopology(header.topology)};
    }
    std::span<Vertex> vertices() const noexcept { return vertices_; }
    std::span<Index> indices() const noexcept { return indices_; }
    MeshTopology topology() const noexcept { return topology_; }
    size_t primitives() const noexcept { return indices_.size() / uint32_t(topology_); }
    void validateIndices() const {
        for (auto index : indices_)
            if (index >= vertices_.size()) throw Error("mesh index {} exceeds {} vertices", index, vertices_.size());
    }

private:
    std::span<Vertex> vertices_;
    std::span<Index> indices_;
    MeshTopology topology_;
};

}
