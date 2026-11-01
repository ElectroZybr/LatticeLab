#pragma once

#include <optional>
#include <transfer/Input.hpp>

#include "Mesh.hpp"

namespace Geometry {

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
