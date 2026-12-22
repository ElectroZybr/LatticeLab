#pragma once

#include <functional>

#include <tasks/Queue.hpp>
#include <transfer/Executor.hpp>
#include <transfer/adapters/Tasks.hpp>

namespace Machine {

/// Where deliveries into the domains of this process arrive: a queue served on the thread
/// that created it (the host) by serve() — in maintain, and by the domains while they
/// drain. Shared by the node and its devices.
class Events final : public Transfer::ExecutorAPI, public Transfer::ServeAPI {
public:
    Events() { queue_.beginServing(); }
    ~Events() {
        executor_.close();
        queue_.endServing();
    }
    Events(const Events&) = delete;
    Events& operator=(const Events&) = delete;

    bool post(std::function<void()> work) override { return executor_.post(std::move(work)); }
    void serve() override { executor_.serve(); }

private:
    Tasks::Queue queue_;
    Transfer::Tasks::Executor executor_{queue_};
};

}
