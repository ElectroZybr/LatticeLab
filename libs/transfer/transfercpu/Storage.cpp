#include "Storage.hpp"

#include <Lattice/tools/Exception.hpp>
#include <algorithm>
#include <limits>
#include <new>

namespace Transfer::Cpu {
using Error = Lattice::Exception<Storage>;
Storage::Storage(DomainId domain, Layout layout) : StorageAPI(domain, layout) {
    if (layout.bytes > std::numeric_limits<std::size_t>::max() ||
        layout.alignment > std::numeric_limits<std::size_t>::max())
        throw Error("CPU allocation exceeds address space");
    alignment_ = std::max(static_cast<std::size_t>(layout.alignment), alignof(std::max_align_t));
    data_ = static_cast<std::byte*>(::operator new(static_cast<std::size_t>(layout.bytes),
                                                 std::align_val_t{alignment_}));
}
Storage::~Storage() { ::operator delete(data_, std::align_val_t{alignment_}); }
WriteLease allocate(DomainId domain, Layout layout) {
    return WriteLease{std::make_unique<Storage>(domain, layout)};
}
std::span<std::byte> map(WriteLease& write) {
    auto* storage = dynamic_cast<Storage*>(&write.storage());
    if (!storage) throw Error("Write storage is not CPU storage");
    return {storage->data_, static_cast<std::size_t>(storage->layout().bytes)};
}
std::span<const std::byte> map(const ReadLease& read) {
    auto* storage = dynamic_cast<const Storage*>(&read.storage());
    if (!storage) throw Error("Read storage is not CPU storage");
    return {storage->data_, static_cast<std::size_t>(storage->layout().bytes)};
}
}
