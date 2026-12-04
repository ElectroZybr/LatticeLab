#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cli/AttachProtocol.hpp"
#include "cli/platform/Attach.hpp"
#include "cli/platform/Platform.hpp"

namespace {

std::atomic<bool> gResized{false};
std::atomic<bool> gInterrupted{false};

#ifndef _WIN32
void onWinch(int) { gResized.store(true); }
#endif

void printUsage(const char* argv0) {
    std::cout << "Usage: " << (argv0 && *argv0 ? argv0 : "lcli") << " [options] [path]\n"
              << "Attach an interactive terminal session to a running LatticeLab CLI.\n\n"
              << "Options:\n"
              << "  -p, --path <path>     Initial tree node path (e.g. /ClassicMD/Universe1 or #12)\n"
              << "  -s, --socket <addr>   Socket or pipe address (defaults to $LATTICE_CLI or auto-discovery)\n"
              << "      --no-logs         Do not print runtime log lines in this session\n"
              << "  -h, --help            Show this help message\n";
}

struct Options {
    std::string path;
    std::string socket;
    bool logs = true;
    bool help = false;
};

bool parseOptions(int argc, char** argv, Options& out, std::string& error) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "-h" || arg == "--help") {
            out.help = true;
            return true;
        }
        if (arg == "--no-logs") {
            out.logs = false;
            continue;
        }
        if (arg == "-p" || arg == "--path") {
            if (i + 1 >= argc) {
                error = std::string(arg) + " requires a value";
                return false;
            }
            out.path = argv[++i];
            continue;
        }
        if (arg == "-s" || arg == "--socket") {
            if (i + 1 >= argc) {
                error = std::string(arg) + " requires a value";
                return false;
            }
            out.socket = argv[++i];
            continue;
        }
        if (!arg.empty() && arg.front() == '-') {
            error = "Unknown option: " + std::string(arg);
            return false;
        }
        if (!out.path.empty()) {
            error = "Unexpected extra positional argument: " + std::string(arg);
            return false;
        }
        out.path = std::string(arg);
    }
    return true;
}

std::optional<std::string> resolveTarget(const Options& options, std::string& error) {
    if (!options.socket.empty()) return options.socket;
    if (const char* env = std::getenv("LATTICE_CLI"); env && *env) return std::string(env);
    const auto candidates = Console::Platform::discoverSockets();
    if (candidates.empty()) {
        error = "No running LatticeLab CLI found (pass --socket or launch from inside LatticeLab)";
        return std::nullopt;
    }
    if (candidates.size() > 1) {
        error = "Multiple running LatticeLab instances found; choose one with --socket:";
        for (const auto& candidate : candidates) error += "\n  " + candidate;
        return std::nullopt;
    }
    return candidates.front();
}

struct RawGuard {
    Console::Platform::RawTerminal terminal;
    bool active = false;
    RawGuard() : active(terminal.enter()) {}
    ~RawGuard() {
        if (active) {
            terminal.leave();
            std::cout << "\033[0 q\033[?25h" << std::flush;
        }
    }
};

}

int main(int argc, char** argv) {
    Options options;
    std::string error;
    if (!parseOptions(argc, argv, options, error)) {
        std::cerr << "lcli: " << error << '\n';
        return 2;
    }
    if (options.help) {
        printUsage(argc > 0 ? argv[0] : "lcli");
        return 0;
    }

    const auto address = resolveTarget(options, error);
    if (!address) {
        std::cerr << "lcli: " << error << '\n';
        return 1;
    }

    auto connection = Console::Platform::connectAttach(*address);
    if (!connection || !connection->valid()) {
        std::cerr << "lcli: could not connect to '" << *address << "'\n";
        return 1;
    }

#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
    struct sigaction sa{};
    sa.sa_handler = onWinch;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGWINCH, &sa, nullptr);
#endif

    RawGuard guard;
    const auto [cols, rows] = Console::Platform::terminalSize();
    if (!connection->writeAll(Console::Attach::encodeHello({options.path, options.logs, cols, rows}))) {
        std::cerr << "lcli: failed to send handshake\n";
        return 1;
    }

    std::string rxBuffer;
    std::string inputBatch;
    char socketChunk[4096];

    while (!gInterrupted.load() && !connection->closed()) {
        if (gResized.exchange(false)) {
            const auto [nextCols, nextRows] = Console::Platform::terminalSize();
            if (!connection->writeAll(Console::Attach::encodeResize(nextCols, nextRows))) break;
        }

        const int ready = connection->waitInputOrSocket(50);
        if (ready < 0) break;

        if (ready & 1) {
            inputBatch.clear();
            while (true) {
                const int byte = guard.terminal.readByte(0);
                if (byte == Console::Platform::NoInput) break;
                if (byte == Console::Platform::EndOfInput) {
                    if (!inputBatch.empty()) {
                        connection->writeAll(
                            Console::Attach::encodeFrame(Console::Attach::FrameType::Data, inputBatch));
                        inputBatch.clear();
                    }
                    connection->writeAll(Console::Attach::encodeFrame(Console::Attach::FrameType::Close, {}));
                    connection->flush();
                    return 0;
                }
                inputBatch.push_back(static_cast<char>(byte));
            }
            if (!inputBatch.empty()) {
                if (!connection->writeAll(Console::Attach::encodeFrame(Console::Attach::FrameType::Data, inputBatch)))
                    break;
            }
        }

        while (true) {
            const int n = connection->read(socketChunk, sizeof(socketChunk));
            if (n > 0) {
                rxBuffer.append(socketChunk, static_cast<size_t>(n));
                continue;
            }
            break;
        }

        Console::Attach::FrameType type{};
        std::string payload;
        bool remoteClosed = false;
        while (true) {
            const auto status = Console::Attach::tryDecodeFrame(rxBuffer, type, payload);
            if (status == Console::Attach::DecodeStatus::Incomplete) break;
            if (status == Console::Attach::DecodeStatus::Invalid) {
                remoteClosed = true;
                break;
            }
            if (type == Console::Attach::FrameType::Data) {
                std::cout.write(payload.data(), static_cast<std::streamsize>(payload.size()));
                std::cout.flush();
            } else if (type == Console::Attach::FrameType::Close) {
                remoteClosed = true;
                break;
            }
        }
        if (remoteClosed) break;
    }

    return 0;
}
