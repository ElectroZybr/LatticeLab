#include "PtySession.hpp"
#include "platform/Platform.hpp"

#include <algorithm>

namespace TerminalWgui {
namespace {
constexpr size_t MaxSnapshotBytes = 256 * 1024;
}

struct PtySession::Impl { mutable Platform::Pty pty; };

PtySession::PtySession() : shell(Platform::defaultShell()), impl_(std::make_unique<Impl>()) {}

PtySession::~PtySession() {
    if (impl_) impl_->pty.close();
}

void PtySession::ensureStarted() {
    if (started_) return;
    started_ = true;
    const auto clampedCols = static_cast<uint32_t>(std::clamp<int64_t>(cols, 1, 1024));
    const auto clampedRows = static_cast<uint32_t>(std::clamp<int64_t>(rows, 1, 512));
    std::vector<std::string> strArgs;
    strArgs.reserve(args.size());
    for (const auto& item : args)
        strArgs.push_back(item.is<std::string>() ? item.require<std::string>() : item.toString());
    impl_->pty.start(shell, command, strArgs, cwd, clampedCols, clampedRows);
    running = impl_->pty.running();
}

void PtySession::appendSnapshot(std::string_view chunk) {
    if (chunk.empty()) return;
    snapshot_.append(chunk);
    if (snapshot_.size() <= MaxSnapshotBytes) return;
    size_t cut = snapshot_.size() - MaxSnapshotBytes;
    if (const size_t newline = snapshot_.find('\n', cut); newline != std::string::npos && newline - cut < 4096)
        cut = newline + 1;
    else
        while (cut < snapshot_.size() && (static_cast<unsigned char>(snapshot_[cut]) & 0xc0) == 0x80) ++cut;
    snapshot_.erase(0, cut);
}

void PtySession::write(std::string_view data) {
    ensureStarted();
    impl_->pty.write(data);
}

void PtySession::resize(uint32_t nextCols, uint32_t nextRows) {
    cols = static_cast<int64_t>(std::clamp<uint32_t>(nextCols, 1, 1024));
    rows = static_cast<int64_t>(std::clamp<uint32_t>(nextRows, 1, 512));
    if (!started_) {
        ensureStarted();
        return;
    }
    impl_->pty.resize(static_cast<uint32_t>(cols), static_cast<uint32_t>(rows));
}

std::string PtySession::read() {
    ensureStarted();
    std::string chunk = impl_->pty.read();
    appendSnapshot(chunk);
    running = impl_->pty.running();
    return chunk;
}

bool PtySession::closed() const {
    if (!started_) return false;
    return !impl_->pty.running();
}

int PtySession::exitCode() const { return impl_->pty.exitCode(); }

void PtySession::restart() {
    impl_->pty.close();
    snapshot_.clear();
    started_ = false;
    ensureStarted();
}

}
