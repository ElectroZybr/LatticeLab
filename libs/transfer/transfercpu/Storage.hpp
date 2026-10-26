#pragma once

#include <transfer/Snapshot.hpp>
#include <transfer/Source.hpp>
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
    friend std::span<std::byte> map(Candidate&);
};
WriteLease allocate(DomainId domain, Layout layout);
std::span<std::byte> map(WriteLease& write);
inline std::span<std::byte> map(Source::Write& write) { return map(write.lease()); }
std::span<const std::byte> map(const ReadLease& read);
std::span<std::byte> map(Candidate& candidate);

class Provider final : public StorageProviderAPI {
public:
    explicit Provider(DomainId domain);
    DomainId domain() const override { return domain_; }
    WriteLease allocate(Layout layout, const StorageRequirementsAPI* requirements = nullptr) override;
    bool acceptsAlias(const StorageAPI& storage,
                      const StorageRequirementsAPI* requirements = nullptr) const override;
private:
    DomainId domain_;
};
}
