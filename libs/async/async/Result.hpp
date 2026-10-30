#pragma once

#include <exception>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

#include "Completion.hpp"

namespace Async {
namespace Detail {
template<class T>
using ResultValue = std::conditional_t<std::is_void_v<T>, std::monostate, std::optional<T>>;
}

/// Completion of work that produces a value; copies share the value.
template<class T>
class Result {
public:
    const Completion& completion() const { return completion_; }
    Completion::Status status() const { return completion_.status(); }
    Subscription subscribe(std::function<void()> callback) const { return completion_.subscribe(std::move(callback)); }

    /// The produced value; rethrows the failure, throws while pending.
    std::add_lvalue_reference_t<T> get() const {
        completion_.requireReady();
        if constexpr (!std::is_void_v<T>) return **value_;
    }

private:
    Result(Completion completion, std::shared_ptr<Detail::ResultValue<T>> value)
        : completion_(std::move(completion)), value_(std::move(value)) {}
    Completion completion_;
    std::shared_ptr<Detail::ResultValue<T>> value_;
    template<class>
    friend class ResultSource;
};

// Like CompletionSource: destruction before resolving fails the result.
template<class T>
class ResultSource {
public:
    Result<T> result() const { return Result<T>{source_.completion(), value_}; }

    /// Runs `work` and resolves with its value or its exception.
    template<class F>
    void run(F& work) {
        try {
            if constexpr (std::is_void_v<T>)
                work();
            else
                value_->emplace(work());
        } catch (...) {
            source_.fail(std::current_exception());
            return;
        }
        source_.succeed();
    }

    /// Resolves with `value` once known elsewhere (an answer from the network); false when already resolved.
    template<class... V>
    bool set(V&&... value) {
        if (source_.completion().status() != Completion::Status::Pending) return false;
        if constexpr (!std::is_void_v<T>) value_->emplace(std::forward<V>(value)...);
        return source_.succeed();
    }

    /// Fails with `error`; false when already resolved.
    bool fail(std::exception_ptr error) { return source_.fail(std::move(error)); }

private:
    CompletionSource source_;
    std::shared_ptr<Detail::ResultValue<T>> value_ = std::make_shared<Detail::ResultValue<T>>();
};
}
