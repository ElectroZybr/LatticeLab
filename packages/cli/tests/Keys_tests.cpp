#include <lattice-test/Tests.hpp>
// Keys, their bindings and the input line, without a terminal.
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>

#include <cli/KeyBindings.hpp>
#include <cli/Keys.hpp>
#include <cli/LineEditor.hpp>
#include <stdio/TomlParser.hpp>

using namespace Console;

namespace {

KeyPress decode(std::string bytes) {
    std::deque<int> rest(bytes.begin() + 1, bytes.end());
    for (auto& byte : rest) byte = static_cast<unsigned char>(byte);
    return decodeKey(static_cast<unsigned char>(bytes[0]), [&](int) {
        if (rest.empty()) return -1;
        const int byte = rest.front();
        rest.pop_front();
        return byte;
    });
}

TEST(Keys_decodesTerminalSequences, Lattice::Fixture) {
    REQUIRE((decode("\x08").name == "Ctrl+Backspace" && decode("\x7f").name == "Backspace"), "backspaces");
    REQUIRE((decode("\x03").name == "Ctrl+C" && decode("\t").name == "Tab" && decode("\r").name == "Enter"),
            "control codes");
    REQUIRE((decode("\033").name == "Esc" && decode("\033\x7f").name == "Alt+Backspace"), "Esc and Alt");
    REQUIRE((decode("\033b").name == "Alt+B" && decode("\033B").name == "Alt+Shift+B"), "Alt letters");
    REQUIRE((decode("\033[D").name == "Left" && decode("\033[1;5D").name == "Ctrl+Left"), "arrows");
    REQUIRE((decode("\033[1;6C").name == "Ctrl+Shift+Right" && decode("\033[1;2H").name == "Shift+Home"), "modifiers");
    REQUIRE((decode("\033[3;5~").name == "Ctrl+Delete" && decode("\033[15~").name == "F5"), "tilde keys");
    REQUIRE((decode("\033OP").name == "F1" && decode("\033OH").name == "Home"), "SS3 keys");
    REQUIRE((decode("ж").text == "ж" && decode("a").text == "a"), "text");
}

TEST(Keys_namesFromConfig, Lattice::Fixture) {
    REQUIRE((canonicalKey("ctrl+shift+left") == "Ctrl+Shift+Left"), "case and order of words");
    REQUIRE((canonicalKey("shift+ctrl+left") == "Ctrl+Shift+Left"), "modifier order");
    REQUIRE((canonicalKey("Ctrl+c") == "Ctrl+C" && canonicalKey("alt+backspace") == "Alt+Backspace"), "keys");
    REQUIRE((!canonicalKey("Hyper+C") && !canonicalKey("Ctrl+Nope") && !canonicalKey("")), "not keys");
}

TEST(Keys_bindIntentsAndTable, Lattice::Fixture) {
    KeyBindings keys;
    REQUIRE((keys.intents("Ctrl+C") == std::vector{Intent::Copy}), "Ctrl+C only copies");
    REQUIRE((keys.rows() == IntentNames.size() && keys.columns() == 2), "fixed intent table");

    const size_t deleteWordRow = size_t(Intent::DeleteWordBack);
    REQUIRE((keys.column("verb").values<std::string>()[deleteWordRow] == "delete_word_back" &&
             keys.column("triggers").values<std::string>()[deleteWordRow] == "Ctrl+Backspace, Ctrl+W, Alt+Backspace"),
            "columns match intent defaults");

    const size_t copyRow = size_t(Intent::Copy);
    const std::string copyTriggers = "ctrl+shift+c, F5";
    keys.write(1, copyRow, &copyTriggers, Lattice::tableType<std::string>());
    REQUIRE((keys.intents("Ctrl+C").empty() && keys.intents("F5") == std::vector{Intent::Copy}),
            "Table::write rebinds intent");
    REQUIRE((keys.column("triggers").values<std::string>()[copyRow] == "Ctrl+Shift+C, F5"),
            "Table::write canonicalizes triggers");
    REQUIRE((keys.changes() == 1), "edit increments changes");

    keys.edit("paste", "Ctrl+P");
    keys.edit("clear", "");
    REQUIRE((keys.intents("Ctrl+P") == std::vector{Intent::Paste} && keys.intents("Ctrl+U").empty()),
            "edit action updates and unbinds");

    bool refusedWrite = false;
    try {
        const std::string bad = "Ctrl+X, Ctrl+Nope";
        keys.write(1, size_t(Intent::Cut), &bad, Lattice::tableType<std::string>());
    } catch (const std::exception&) { refusedWrite = true; }
    REQUIRE((refusedWrite && keys.intents("Ctrl+X") == std::vector{Intent::Cut} &&
             keys.column("triggers").values<std::string>()[size_t(Intent::Cut)] == "Ctrl+X"),
            "invalid Table::write rolls back cell and keeps binding");

    bool refusedVerbWrite = false;
    try {
        const std::string otherVerb = "other";
        keys.write(0, copyRow, &otherVerb, Lattice::tableType<std::string>());
    } catch (const std::exception&) { refusedVerbWrite = true; }
    REQUIRE((refusedVerbWrite), "verb column is read-only");
}

TEST(Keys_presetRoundTrip, Lattice::Fixture) {
    const auto temp = std::filesystem::temp_directory_path() /
                      ("cli-binds-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temp);
    const auto preset = temp / "custom.toml";
    const auto saved = temp / "saved.toml";
    const auto broken = temp / "broken.toml";

    std::ofstream(preset) << "[binds]\ncopy = \"Alt+C\"\npaste = [\"Ctrl+P\"]\nclear = \"\"\n";
    std::ofstream(broken) << "[binds]\nunknown_intent = \"Ctrl+K\"\n";

    TomlParser toml;
    IOSubsystem io{{&toml}};
    KeyBindings keys;

    REQUIRE((keys.loadPreset(io, preset)), "preset with partial binds loads cleanly");
    REQUIRE((keys.changes() == 0), "loadPreset resets change counter");
    REQUIRE((keys.intents("Alt+C") == std::vector{Intent::Copy} &&
             keys.intents("Ctrl+P") == std::vector{Intent::Paste} && keys.intents("Ctrl+U").empty() &&
             keys.intents("Enter") == std::vector{Intent::Submit}),
            "preset overrides listed intents and keeps unlisted defaults");

    REQUIRE((!keys.loadPreset(io, broken)), "preset with unknown intent fails");
    REQUIRE((keys.intents("Alt+C") == std::vector{Intent::Copy}), "failed preset keeps existing bindings");

    keys.edit("cut", "Alt+X");
    REQUIRE((keys.changes() == 1), "editing after loadPreset increments changes");
    io.write(saved, keys.capture());

    KeyBindings reloaded;
    REQUIRE((reloaded.loadPreset(io, saved)), "captured CLI preset reloads");
    REQUIRE((reloaded.intents("Alt+C") == std::vector{Intent::Copy} &&
             reloaded.intents("Alt+X") == std::vector{Intent::Cut} && reloaded.intents("Ctrl+U").empty()),
            "captured edits round-trip");

    std::filesystem::remove_all(temp);
}

TEST(Keys_editLikeATextField, Lattice::Fixture) {
    LineEditor line;
    line.insert("cd outer/vessel");
    REQUIRE((line.apply(Intent::DeleteWordBack) && line.text() == "cd outer/"), "a word back");
    REQUIRE((line.apply(Intent::DeleteWordBack) && line.text() == "cd "), "over the separator");
    REQUIRE((!line.apply(Intent::Copy)), "nothing to copy without a selection");
    line.insert("тест word");
    line.apply(Intent::SelectWordLeft);
    REQUIRE((line.apply(Intent::Cut) && line.text() == "cd тест " && line.clipboard() == "word"), "cut a word");
    line.apply(Intent::Home);
    line.apply(Intent::WordRight);
    line.apply(Intent::SelectRight);
    REQUIRE((line.selection() == std::pair<size_t, size_t>{2, 3}), "select a character");
    line.apply(Intent::Paste);
    REQUIRE((line.text() == "cdwordтест "), "paste over the selection");
    line.apply(Intent::SelectAll);
    line.insert("x");
    REQUIRE((line.text() == "x" && line.apply(Intent::Clear) && line.text().empty()), "replace all, clear");
}

}
