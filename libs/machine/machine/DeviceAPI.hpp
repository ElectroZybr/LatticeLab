#pragma once

#include <transfer/Domain.hpp>

namespace Machine {

/// A device of a node: what runs work, with the memory it works in. Placement chooses
/// devices by this role; local access is the concrete type (CpuDevice, GpuDevice).
class DeviceAPI {
public:
    virtual ~DeviceAPI() = default;
    virtual Transfer::DomainAPI& memory() = 0;
};

}
