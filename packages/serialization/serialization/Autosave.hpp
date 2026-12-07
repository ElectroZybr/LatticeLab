#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace Serialization {

class Serializer;

// Writes the user layer on a timer when it has changed, and always on a clean exit.
class Autosave final {
public:
    explicit Autosave(Serializer& serializer) : serializer_(serializer) {}

    double interval = 30.0; // seconds
    bool enabled = true;

    // Host thread, from maintain.
    void tick();

    // A service only to learn about the exit: stopping comes before the tree is destroyed.
    void run();
    void requestStop();

private:
    using Clock = std::chrono::steady_clock;

    void saveIfChanged();

    Serializer& serializer_;
    uint64_t saved_ = 0;
    Clock::time_point last_ = Clock::now();
    std::mutex mutex_;
    std::condition_variable stopped_;
    bool stopping_ = false;
};

}
