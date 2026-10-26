#pragma once
#include <exception>
#include <functional>
#include <mutex>
#include <memory>

namespace Transfer::Detail {
struct Observer {
    std::mutex mutex;
    std::function<void()> callback;
};

inline std::exception_ptr invoke(const std::shared_ptr<Observer>& observer) {
    std::function<void()> callback;
    {
        std::lock_guard lock(observer->mutex);
        callback = observer->callback;
    }
    try {
        if (callback) callback();
    } catch (...) { return std::current_exception(); }
    return {};
}
}
