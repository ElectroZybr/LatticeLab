#pragma once

#include <functional>

#include <tasks/Queue.hpp>
#include <transfer/Executor.hpp>
#include <transfertasks/Executor.hpp>

namespace Machine {

/// Where deliveries into the domains of this process arrive: a queue served on the thread
/// that created it (the host) by progress() — in maintain, and by the domains while they
/// drain. Shared by the node and its devices.
class Events final : public Transfer::ExecutorAPI, public Transfer::ProgressAPI {
public:
    Events() { queue_.beginServing(); }
    ~Events() {
        executor_.close();
        queue_.endServing();
    }
    Events(const Events&) = delete;
    Events& operator=(const Events&) = delete;

    bool post(std::function<void()> work) override { return executor_.post(std::move(work)); }
    void progress() override { executor_.progress(); }

private:
    Tasks::Queue queue_;
    Transfer::Tasks::Executor executor_{queue_};
};

}
