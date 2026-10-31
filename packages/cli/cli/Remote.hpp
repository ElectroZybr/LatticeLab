#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "Terminal.hpp"

namespace Console {

/**
 @file Remote.hpp
 @brief CLI других нод, куда терминал отсюда уходит командой `session <name>`.

 Реализацию держит другой пакет (Nodes) и передаёт её CLI своей командой `session`; CLI
 вызывает её только на host.
*/

/// What a session there showed, in its order: text, a path, a menu, a status, completions;
/// Closed ends the session (`text` — why, empty when it ended as asked).
struct RemoteOutput {
    enum class Kind : uint8_t { Text, Path, Menu, Status, Completion, Closed };
    Kind kind = Kind::Text;
    std::string text;
    Terminal::Menu menu;
    Terminal::Completion completion;
};

class Remotes {
public:
    virtual ~Remotes() = default;

    /// A session on `name`; throws why it cannot be opened.
    virtual uint64_t open(std::string_view name) = 0;
    /// A typed line, text to complete, or the end of input (`closed`, also `exit`).
    virtual void input(uint64_t session, Terminal::Input input) = 0;
    /// What came back since the last call.
    virtual std::vector<RemoteOutput> poll(uint64_t session) = 0;
};

}
