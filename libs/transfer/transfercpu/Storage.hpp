#pragma once

#include <transfer/Transfer.hpp>
#include <cstddef>

namespace Transfer::Cpu {
class Storage final : public StorageAPI {
public:
    Storage(DomainId domain, Layout layout);
    ~Storage() override;
    Storage(const Storage&) = delete;
    Storage& operator=(const Storage&) = delete;
private:
    std::byte* data_;
    std::size_t alignment_;
    friend std::span<std::byte> map(WriteLease&);
    friend std::span<const std::byte> map(const ReadLease&);
};
WriteLease allocate(DomainId domain, Layout layout);
std::span<std::byte> map(WriteLease& write);
std::span<const std::byte> map(const ReadLease& read);
}
