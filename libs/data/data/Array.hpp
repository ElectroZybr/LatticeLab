#pragma once

#include <optional>
#include <utility>

#include <transfercpu/Storage.hpp>

#include "ArrayView.hpp"

namespace Data {

/// A fixed-layout array resource. Transfer owns its bounded allocations, versions and
/// readiness; typed handles borrow native CPU spans once, before the element loop.
/// Provider and writer belong to one execution context. Readers retain immutable leases.
template<class T>
class Array {
    static_assert(!std::is_const_v<T> && !std::is_volatile_v<T>);

public:
    class Read {
    public:
        /// Also accepts a ready lease delivered by Transfer, independently of the owner.
        explicit Read(::Transfer::ReadLease lease)
            : lease_(std::move(lease)),
              view_(ArrayView<const T>::fromBytes(::Transfer::Cpu::map(lease_), lease_.storage().layout().schema)) {}
        Read(Read&&) noexcept = default;
        Read& operator=(Read&&) noexcept = default;

        std::span<const T> values() const& {
            lease_.storage(); // reject moved/released handles, before exposing the cached span
            return view_.values();
        }
        std::span<const T> values() const&& = delete;
        ::Transfer::Stamp stamp() const { return lease_.stamp(); }
        void releaseAfter(const ::Transfer::Completion& consumed) { lease_.releaseAfter(consumed); }

    private:
        ::Transfer::ReadLease lease_;
        ArrayView<const T> view_;
    };

    class Write {
    public:
        Write(Write&&) noexcept = default;
        Write& operator=(Write&&) noexcept = default;

        /// Every acquired allocation must be filled in full; old contents are unspecified.
        std::span<T> values() & {
            write_.lease().storage(); // publication/move consumes the lease
            return view_.values();
        }
        std::span<T> values() && = delete;
        ::Transfer::Snapshot publish(::Transfer::Changes changes = ::Transfer::Changes::full(),
                                     ::Transfer::Completion produced = {}) {
            return write_.publish(std::move(changes), std::move(produced));
        }

    private:
        explicit Write(::Transfer::Source::Write write)
            : write_(std::move(write)),
              view_(ArrayView<T>::fromBytes(::Transfer::Cpu::map(write_), write_.lease().storage().layout().schema)) {}
        ::Transfer::Source::Write write_;
        ArrayView<T> view_;
        friend class Array;
    };

    Array(::Transfer::DatasetId dataset, ::Transfer::StorageProviderAPI& provider, size_t count,
          ::Transfer::PoolLimits limits = {})
        : layout_(layout(count)), source_(dataset, provider, layout_, limits) {}

    static ::Transfer::Layout layout(size_t count) {
        return {.bytes = ArrayView<T>::bytes(count), .alignment = alignof(T), .schema = ArrayView<T>::schema()};
    }
    ::Transfer::Layout layout() const noexcept { return layout_; }
    size_t size() const noexcept { return layout_.bytes / sizeof(T); }

    std::optional<Write> tryWrite() {
        if (auto write = source_.tryWrite()) return Write{std::move(*write)};
        return {};
    }

    /// Empty before publication or while the latest producer is pending. A failed
    /// producer is reported; no implicit wait or fallback to an older cached version.
    std::optional<Read> tryRead() const {
        auto snapshot = source_.latest();
        if (!snapshot || snapshot->produced().status() == ::Transfer::Completion::Status::Pending) return {};
        return Read{snapshot->read()};
    }

    ::Transfer::Completion whenWritable() const { return source_.whenWritable(); }
    void close() { source_.close(); }
    ::Transfer::Source& source() noexcept { return source_; }
    const ::Transfer::Source& source() const noexcept { return source_; }

private:
    const ::Transfer::Layout layout_;
    ::Transfer::Source source_;
};

}
