#pragma once

#include <optional>
#include <utility>

#include <transfercpu/Storage.hpp>
#include "ArrayView.hpp"

namespace Data {

namespace Cpu {
template<class T>
struct ArrayAccess {
    using ReadView = ArrayView<const T>;
    using WriteView = ArrayView<T>;

    static ReadView read(const ::Transfer::ReadLease& lease) {
        return ReadView::fromBytes(::Transfer::Cpu::map(lease), lease.storage().layout().schema);
    }
    static WriteView write(::Transfer::WriteLease& lease) {
        return WriteView::fromBytes(::Transfer::Cpu::map(lease), lease.storage().layout().schema);
    }
};
}

/// A fixed-layout array resource. Transfer owns its bounded allocations, versions and
/// readiness; typed handles acquire native views once, before the element loop/dispatch.
/// Provider and writer belong to one execution context. Readers retain immutable leases.
template<class T, class Access = Cpu::ArrayAccess<T>>
class Array {
    static_assert(!std::is_const_v<T> && !std::is_volatile_v<T>);

public:
    using ReadView = typename Access::ReadView;
    using WriteView = typename Access::WriteView;

    class Read {
    public:
        /// Also accepts a ready lease delivered by Transfer, independently of the owner.
        explicit Read(::Transfer::ReadLease lease) : lease_(std::move(lease)), view_(Access::read(lease_)) {}
        Read(Read&&) noexcept = default;
        Read& operator=(Read&&) noexcept = default;

        auto values() const&
            requires requires(ReadView v) { v.values(); }
        {
            lease_.storage(); // reject moved/released handles, before exposing the cached span
            return view_.values();
        }
        auto values() const&&
            requires requires(ReadView v) { v.values(); }
        = delete;
        ReadView view() const& {
            lease_.storage();
            return view_;
        }
        ReadView view() const&& = delete;
        ::Transfer::Stamp stamp() const { return lease_.stamp(); }
        ::Transfer::Snapshot snapshot() const { return lease_.snapshot(); }
        ::Transfer::DomainId domain() const { return lease_.storage().domain(); }
        void releaseAfter(const ::Transfer::Completion& consumed) { lease_.releaseAfter(consumed); }

    private:
        ::Transfer::ReadLease lease_;
        ReadView view_;
    };

    class Write {
    public:
        Write(Write&&) noexcept = default;
        Write& operator=(Write&&) noexcept = default;

        /// Every acquired allocation must be filled in full; old contents are unspecified.
        auto values() &
            requires requires(WriteView v) { v.values(); }
        {
            write_.lease().storage(); // publication/move consumes the lease
            return view_.values();
        }
        auto values() &&
            requires requires(WriteView v) { v.values(); }
        = delete;
        WriteView view() & {
            write_.lease().storage();
            return view_;
        }
        WriteView view() && = delete;
        ::Transfer::Snapshot publish(::Transfer::Changes changes = ::Transfer::Changes::full(),
                                     ::Transfer::Completion produced = {}) {
            return write_.publish(std::move(changes), std::move(produced));
        }

    private:
        explicit Write(::Transfer::Source::Write write)
            : write_(std::move(write)), view_(Access::write(write_.lease())) {}
        ::Transfer::Source::Write write_;
        WriteView view_;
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
