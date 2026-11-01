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

class ServeAPI {
public:
    virtual ~ServeAPI() = default;
    virtual void serve() = 0; // nonblocking; driven by the application/service
};
}
