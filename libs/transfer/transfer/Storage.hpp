#pragma once

#include "Types.hpp"
#include <memory>

namespace Transfer {
// Storage identity/layout are immutable. A backend may expose mutable mapping only
// through WriteLease. Raw mappings must not survive publication.
class StorageAPI {
public:
    StorageAPI(DomainId domain, Layout layout);
    virtual ~StorageAPI() = default;
    DomainId domain() const { return domain_; }
    Layout layout() const { return layout_; }
private:
    const DomainId domain_;
    const Layout layout_;
};
class WriteLease {
public:
    explicit WriteLease(std::unique_ptr<StorageAPI> storage);
    WriteLease(WriteLease&&) noexcept = default;
    WriteLease& operator=(WriteLease&&) noexcept = default;
    StorageAPI& storage() const;
private:
    std::unique_ptr<StorageAPI> storage_;
    friend class Source;
    friend class Candidate;
};

// Native requirements are backend-defined, type-safe extensions. An unrecognized
// requirement must be rejected rather than silently ignored.
struct StorageRequirementsAPI {
    virtual ~StorageRequirementsAPI() = default;
};
class StorageProviderAPI {
public:
    virtual ~StorageProviderAPI() = default;
    virtual DomainId domain() const = 0;
    virtual WriteLease allocate(Layout layout, const StorageRequirementsAPI* requirements = nullptr) = 0;
    virtual bool acceptsAlias(const StorageAPI& storage,
                              const StorageRequirementsAPI* requirements = nullptr) const = 0;
};
}
