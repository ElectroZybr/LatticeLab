#pragma once

#include "Executor.hpp"
#include "Storage.hpp"
#include "Transport.hpp"

namespace Transfer {
// A domain as its consumers see it: where their copies are allocated, the transport that
// brings data in, and the serial context deliveries arrive in. Its owner closes the
// transport after every Link into it drained.
class DomainAPI {
public:
    virtual ~DomainAPI() = default;
    virtual StorageProviderAPI& provider() = 0;
    virtual TransportAPI& transport() = 0;
    virtual ExecutorAPI& executor() = 0;
    // Serves the domain without blocking: deliveries waiting in the executor, native
    // completions of the transport. In the executor's context; also while its consumers
    // drain, when nothing else serves it.
    virtual void progress() = 0;
};
}
