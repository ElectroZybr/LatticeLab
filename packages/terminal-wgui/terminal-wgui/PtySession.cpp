#include "PtySession.hpp"

#include <algorithm>

namespace TerminalWgui {
namespace {
constexpr size_t MaxSnapshotBytes = 256 * 1024;
}

PtySession::PtySession() : shell(Platform::defaultShell()) {}

PtySession::~PtySession() { pty_.close(); }

void PtySession::ensureStarted() {
    if (started_) return;
    started_ = true;
    const auto clampedCols = static_cast<uint32_t>(std::clamp<int64_t>(cols, 1, 1024));
    const auto clampedRows = static_cast<uint32_t>(std::clamp<int64_t>(rows, 1, 512));
    std::vector<std::string> strArgs;
    strArgs.reserve(args.size());
    for (const auto& item : args)
        strArgs.push_back(item.is<std::string>() ? item.require<std::string>() : item.toString());
    pty_.start(shell, command, strArgs, cwd, clampedCols, clampedRows);
    running = pty_.running();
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
    pty_.write(data);
}

void PtySession::resize(uint32_t nextCols, uint32_t nextRows) {
    cols = static_cast<int64_t>(std::clamp<uint32_t>(nextCols, 1, 1024));
    rows = static_cast<int64_t>(std::clamp<uint32_t>(nextRows, 1, 512));
    if (!started_) {
        ensureStarted();
        return;
    }
    pty_.resize(static_cast<uint32_t>(cols), static_cast<uint32_t>(rows));
}

std::string PtySession::read() {
    ensureStarted();
    std::string chunk = pty_.read();
    appendSnapshot(chunk);
    running = pty_.running();
    return chunk;
}

bool PtySession::closed() const {
    if (!started_) return false;
    return !pty_.running();
}

void PtySession::restart() {
    pty_.close();
    snapshot_.clear();
    started_ = false;
    ensureStarted();
}

}
