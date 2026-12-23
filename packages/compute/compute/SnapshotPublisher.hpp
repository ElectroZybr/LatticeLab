#pragma once

#include <Lattice/kernel/Revision.hpp>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include <compute/Placement.hpp>

#include "Policy.hpp"

namespace Compute {

/// Неизменяемый снимок всех таблиц `Compute` для чтения на host-потоке без мьютексов.
struct TableSnapshot {
    std::vector<FunctionRow> functions;
    uint64_t functionsStamp = 1;
    std::vector<PlacementRule> placement;
    uint64_t placementStamp = 1;
    std::vector<OpRow> ops;
    uint64_t opsStamp = 1;
    std::vector<EdgeRow> edges;
    uint64_t edgesStamp = 1;
    std::vector<ModelRow> model;
    uint64_t modelStamp = 1;
    size_t programCount = 0;
};

/// Lock-free публикация снимков таблиц из потока-владельца `Compute` в host-поток.
class SnapshotPublisher final {
public:
    SnapshotPublisher() : host_(std::make_unique<TableSnapshot>()) {}
    ~SnapshotPublisher() { delete pending_.exchange(nullptr, std::memory_order_acq_rel); }
    SnapshotPublisher(const SnapshotPublisher&) = delete;
    SnapshotPublisher& operator=(const SnapshotPublisher&) = delete;

    void publishOnOwner(std::vector<FunctionRow> functions, std::vector<ModelRow> model,
                        const PlacementTable& placement, const PlanTables& plan, size_t programCount) {
        if (functions != functions_) {
            functions_ = std::move(functions);
            ++functionsStamp_;
        }
        if (model != model_) {
            model_ = std::move(model);
            ++modelStamp_;
        }
        const Stamps current{.functions = functionsStamp_,
                             .placement = placement.stamp(),
                             .ops = plan.opsStamp(),
                             .edges = plan.edgesStamp(),
                             .model = modelStamp_,
                             .programCount = programCount};
        if (current == publishedStamps_) return;
        publishedStamps_ = current;

        auto* snap = new TableSnapshot{.functions = functions_,
                                       .functionsStamp = current.functions,
                                       .placement = placement.rules(),
                                       .placementStamp = current.placement,
                                       .ops = plan.ops(),
                                       .opsStamp = current.ops,
                                       .edges = plan.edges(),
                                       .edgesStamp = current.edges,
                                       .model = model_,
                                       .modelStamp = current.model,
                                       .programCount = current.programCount};
        delete pending_.exchange(snap, std::memory_order_acq_rel);
    }

    void resetOwner() {
        functions_.clear();
        ++functionsStamp_;
        model_.clear();
        ++modelStamp_;
        publishedStamps_ = {};
    }

    void pullOnHost() {
        auto* fresh = pending_.exchange(nullptr, std::memory_order_acq_rel);
        if (!fresh) return;
        const size_t prevCount = host_->programCount;
        host_.reset(fresh);
        if (prevCount != host_->programCount) programsRevision.bump();
    }

    void resetHost() {
        delete pending_.exchange(nullptr, std::memory_order_acq_rel);
        const size_t prevCount = host_->programCount;
        host_ = std::make_unique<TableSnapshot>();
        if (prevCount != 0) programsRevision.bump();
    }

    const TableSnapshot& current() const noexcept { return *host_; }

    Lattice::Revision programsRevision;

private:
    struct Stamps {
        uint64_t functions = 0, placement = 0, ops = 0, edges = 0, model = 0;
        size_t programCount = 0;
        bool operator==(const Stamps&) const = default;
    };

    std::atomic<TableSnapshot*> pending_{nullptr};
    std::unique_ptr<const TableSnapshot> host_;

    std::vector<FunctionRow> functions_;
    uint64_t functionsStamp_ = 1;
    std::vector<ModelRow> model_;
    uint64_t modelStamp_ = 1;
    Stamps publishedStamps_{};
};

} // namespace Compute
