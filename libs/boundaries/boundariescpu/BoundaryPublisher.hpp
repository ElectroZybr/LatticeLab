#pragma once

#include <cstdint>

#include <Lattice/kernel/PipelineAPI.hpp>
#include <boundaries/BoundarySource.hpp>
#include <transfer-cpu/Storage.hpp>

#include "Domain.hpp"

namespace Boundaries::Cpu {

/// Стадия публикации границ: новая версия блока Published — только при смене коробки или формы домена.
class BoundaryPublisher final : public BoundarySourceAPI, public Lattice::PipelineAPI {
public:
    BoundaryPublisher(const Domain& domain, Transfer::StorageProviderAPI& host) : domain_(domain), host_(host) {
        run();
    }

    void run() override {
        if (domain_.version() == published_) return;
        const auto& program = domain_.geometry().program();
        auto write = host_.allocate({.bytes = Published::bytes(program), .alignment = 16, .schema = Published::Schema});
        Published::encode(Transfer::Cpu::map(write), domain_.space(), program);
        boundaries_.publish(std::move(write));
        published_ = domain_.version();
    }

    Transfer::Source& boundaries() override { return boundaries_; }

private:
    const Domain& domain_;
    Transfer::StorageProviderAPI& host_;
    Transfer::Source boundaries_{Transfer::uniqueDataset()};
    uint64_t published_ = 0;
};

}
