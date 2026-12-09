#include "Autosave.hpp"
#include "Serializer.hpp"

#include <exception>
#include <lattice-messages/Messages.hpp>

namespace Serialization {

void Autosave::tick() {
    if (!enabled) return;
    const auto now = Clock::now();
    if (now - last_ < std::chrono::duration<double>(interval)) return;
    last_ = now;
    saveIfChanged();
}

void Autosave::saveIfChanged() {
    const auto revision = serializer_.revision();
    if (revision == saved_) return;
    try {
        serializer_.save(std::nullopt);
        saved_ = revision;
    } catch (const std::exception& error) { Lattice::Message::warning("Autosave", "{}", error.what()); }
}

void Autosave::run() {
    std::unique_lock lock(mutex_);
    stopped_.wait(lock, [this] { return stopping_; });
}

void Autosave::requestStop() {
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        stopping_ = true;
    }
    saveIfChanged();
    stopped_.notify_all();
}

}
