#pragma once

#include <transfer/Input.hpp>
#include <transfercpu/Storage.hpp>
#include "MeshView.hpp"

namespace Geometry {

/// CPU mesh with fixed capacities and variable logical counts/topology. Source owns the
/// bounded pool; no mesh-specific versioning, queues, copies or reader lifetime protocol.
template<class Vertex, class Index = uint32_t>
class Mesh {
    static_assert(!std::is_const_v<Vertex> && !std::is_const_v<Index>);
    using Format = MeshFormat<Vertex, Index>;

public:
    using View = MeshView<Vertex, Index>;
    using ConstView = MeshView<const Vertex, const Index>;
    class Read {
    public:
        explicit Read(Transfer::ReadLease lease) : Read(std::move(lease), TrustedIndices{}) { view_.validateIndices(); }
        Read(Read&&) noexcept = default;
        Read& operator=(Read&&) noexcept = default;
        ConstView view() const& {
            lease_.storage();
            return view_;
        }
        ConstView view() const&& = delete;
        Transfer::Stamp stamp() const { return lease_.stamp(); }
        Transfer::DomainId domain() const { return lease_.storage().domain(); }
        Transfer::Snapshot snapshot() const { return lease_.snapshot(); }
        void releaseAfter(const Transfer::Completion& consumed) { lease_.releaseAfter(consumed); }

    private:
        struct TrustedIndices {};
        Read(Transfer::ReadLease lease, TrustedIndices)
            : lease_(std::move(lease)),
              view_(ConstView::fromBytes(Transfer::Cpu::map(lease_), lease_.storage().layout().schema)) {}
        Transfer::ReadLease lease_;
        ConstView view_;
        friend class Mesh;
        template<class, class>
        friend class MeshInput;
    };
    class Write {
    public:
        Write(Write&&) noexcept = default;
        Write& operator=(Write&&) noexcept = default;
        View view() & {
            write_.lease().storage();
            return view_;
        }
        View view() && = delete;
        Transfer::Snapshot publish() {
            write_.lease().storage();
            view_.validateIndices();
            return write_.publish();
        }

    private:
        Write(Transfer::Source::Write write, typename Format::Header header)
            : write_(std::move(write)), view_([&] {
                  auto bytes = Transfer::Cpu::map(write_);
                  std::memset(bytes.data(), 0, bytes.size()); // padding/unused capacity is published too
                  std::memcpy(bytes.data(), &header, sizeof(header));
                  return View::fromBytes(bytes, Format::schema());
              }()) {}
        Transfer::Source::Write write_;
        View view_;
        friend class Mesh;
    };

    Mesh(Transfer::DatasetId dataset, Transfer::StorageProviderAPI& provider, size_t vertexCapacity,
         size_t indexCapacity, Transfer::PoolLimits limits = {})
        : vertexCapacity_(vertexCapacity), indexCapacity_(indexCapacity),
          source_(dataset, provider, Format::layout(vertexCapacity, indexCapacity), limits) {}
    std::optional<Write> tryWrite(size_t vertices, size_t indices, MeshTopology topology = MeshTopology::Triangles) {
        const auto header = Format::header(vertices, indices, vertexCapacity_, indexCapacity_, topology);
        if (auto write = source_.tryWrite()) return Write{std::move(*write), header};
        return {};
    }
    std::optional<Read> tryRead() const {
        auto snapshot = source_.latest();
        if (!snapshot || snapshot->produced().status() == Transfer::Completion::Status::Pending) return {};
        return Read{snapshot->read(), typename Read::TrustedIndices{}}; // publication validated its indices
    }
    size_t vertexCapacity() const noexcept { return vertexCapacity_; }
    size_t indexCapacity() const noexcept { return indexCapacity_; }
    Transfer::Source& source() noexcept { return source_; } // raw interop writers must uphold mesh invariants
    Transfer::Completion whenWritable() const { return source_.whenWritable(); }
    void close() { source_.close(); }

private:
    const size_t vertexCapacity_, indexCapacity_;
    Transfer::Source source_;
};

template<class Vertex, class Index = uint32_t>
class MeshInput {
    using MeshType = Mesh<Vertex, Index>;

public:
    using Read = typename MeshType::Read;
    MeshInput(Transfer::Source& source, Transfer::DomainAPI& domain, Transfer::LinkOptions options = {})
        : input_(source, domain, options) {}
    MeshInput(MeshType& source, Transfer::DomainAPI& domain, Transfer::LinkOptions options = {})
        : MeshInput(source.source(), domain, options) {}
    std::optional<Read> tryRead() const {
        auto lease = input_.tryRead();
        if (!lease) return {};
        Read read{std::move(*lease), typename Read::TrustedIndices{}};
        if (validated_ != read.stamp()) {
            read.view().validateIndices();
            validated_ = read.stamp();
        }
        return read;
    }
    Transfer::TransferStats stats() const { return input_.stats(); }
    std::exception_ptr error() const { return input_.error(); }
    void close() { input_.close(); }
    bool idle() const { return input_.idle(); }

private:
    Transfer::Input input_;
    mutable std::optional<Transfer::Stamp> validated_; // validation cache only; payload/version lives in Input
};

}
