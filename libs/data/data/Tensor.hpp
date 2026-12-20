#pragma once

#include <cstddef>
#include <optional>
#include <utility>

#include "Array.hpp"
#include "TensorView.hpp"

namespace Data {

/// Владеющий тензор фиксированной формы поверх `Array<T>`; форма не хранится в байтах —
/// читатель доставленной версии интерпретирует её сам через `Data::Cpu::read<T, Rank>`.
template<class T, size_t Rank>
class Tensor {
public:
    using Shape = typename TensorView<T, Rank>::Shape;

    explicit Tensor(const Shape& shape, Transfer::PoolLimits limits = {.buffers = 2})
        : Tensor(Transfer::uniqueDataset(), shape, limits) {}
    Tensor(Transfer::DatasetId dataset, const Shape& shape, Transfer::PoolLimits limits = {.buffers = 2})
        : shape_(shape), elements_(dataset, TensorView<T, Rank>::count(shape), limits) {}

    const Shape& shape() const noexcept { return shape_; }
    size_t size() const noexcept { return elements_.size(); }
    const Transfer::Layout& layout() const noexcept { return elements_.layout(); }

    std::optional<Transfer::WriteLease> write(Transfer::DomainAPI& domain) { return elements_.write(domain); }
    Transfer::Snapshot publish(Transfer::WriteLease lease, Async::Completion produced = {}) {
        return elements_.publish(std::move(lease), std::move(produced));
    }
    Transfer::Delivery read(const Transfer::Snapshot& version, Transfer::DomainAPI& domain) {
        return elements_.read(version, domain);
    }
    std::optional<Transfer::ReadLease> read() const { return elements_.read(); }
    void relayout(const Shape& shape) {
        elements_.relayout(TensorView<T, Rank>::count(shape));
        shape_ = shape;
    }

    Async::Completion whenWritable(Transfer::DomainAPI& domain) { return elements_.whenWritable(domain); }
    Transfer::PoolStats poolStats(Transfer::DomainAPI& domain) const { return elements_.poolStats(domain); }
    void close() { elements_.close(); }
    bool idle() const { return elements_.idle(); }

    Transfer::Versions& versions() noexcept { return elements_.versions(); }
    const Transfer::Versions& versions() const noexcept { return elements_.versions(); }
    Transfer::SourceAPI& source() noexcept { return elements_.source(); }
    const Transfer::SourceAPI& source() const noexcept { return elements_.source(); }

private:
    Shape shape_;
    Array<T> elements_;
};

} // namespace Data
