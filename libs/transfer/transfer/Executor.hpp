#pragma once

#include <functional>

namespace Transfer {
class ExecutorAPI {
public:
    virtual ~ExecutorAPI() = default;
    // Serial context: accepted work must run to completion and never overlap.
    // true = accepted (may run inline), false = closed, callback was not invoked.
    virtual bool post(std::function<void()> work) = 0;
};

class ProgressAPI {
public:
    virtual ~ProgressAPI() = default;
    virtual void progress() = 0; // nonblocking; driven by the application/service
};
}
