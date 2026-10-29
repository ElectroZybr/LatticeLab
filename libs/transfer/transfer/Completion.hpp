#pragma once

#include <exception>
#include <functional>
#include <memory>

namespace Transfer {
namespace Detail {
struct CompletionState;
struct Observer;
}

// Cancellation prevents callbacks that have not yet been claimed. It does not join
// an executing callback; receivers must have an independent lifetime (e.g. weak_ptr).
class Subscription {
public:
    Subscription() = default;
    Subscription(Subscription&&) noexcept = default;
    Subscription& operator=(Subscription&&) noexcept;
    ~Subscription();
    void reset();

private:
    explicit Subscription(std::shared_ptr<Detail::Observer> observer);
    std::shared_ptr<Detail::Observer> observer_;
    friend class Completion;
    friend class Source;
    friend class Replica;
    friend class Link;
};

class Completion {
public:
    enum class Status { Pending, Ready, Failed };
    Completion(); // already ready
    Status status() const;
    void requireReady() const;
    Subscription subscribe(std::function<void()> callback) const;
    std::exception_ptr observerError() const;

private:
    explicit Completion(std::shared_ptr<Detail::CompletionState> state);
    void retain(std::shared_ptr<const void> pin) const;
    std::shared_ptr<Detail::CompletionState> state_;
    friend class CompletionSource;
    friend class ReadLease;
    friend class Source;
    friend class Candidate;
};

// A producer must outlive its work. Destruction of an unresolved source fails it
// and releases pins; asynchronous backends own the source until work really ends.
class CompletionSource {
public:
    CompletionSource();
    CompletionSource(const CompletionSource&) = delete;
    CompletionSource& operator=(const CompletionSource&) = delete;
    ~CompletionSource();
    Completion completion() const;
    bool succeed();
    bool fail(std::exception_ptr error);

private:
    bool finish(std::exception_ptr error);
    std::shared_ptr<Detail::CompletionState> state_;
    std::exception_ptr abandoned_;
};
}
