#include <lattice-test/Tests.hpp>
// Keys, their bindings and the input line, without a terminal.
#include <deque>
#include <string>
#include <unordered_map>

#include <cli/KeyBindings.hpp>
#include <cli/Keys.hpp>
#include <cli/LineEditor.hpp>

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
    struct MemoryIO final : Lattice::DocumentIO {
        mutable std::unordered_map<std::string, Lattice::Document> files;
        Lattice::Document read(const std::filesystem::path& p) const override { return files.at(p.string()); }
        void write(const std::filesystem::path& p, const Lattice::Document& d) const override { files[p.string()] = d; }
        bool supports(const std::filesystem::path&) const override { return true; }
    } io;

    io.files["custom.toml"] = Lattice::Document{Lattice::Object{
        {"binds", Lattice::Object{{"copy", "Alt+C"}, {"paste", Lattice::Array{"Ctrl+P"}}, {"clear", ""}}}}};
    io.files["broken.toml"] =
        Lattice::Document{Lattice::Object{{"binds", Lattice::Object{{"unknown_intent", "Ctrl+K"}}}}};
    KeyBindings keys;

    REQUIRE((keys.loadPreset(io, "custom.toml")), "preset with partial binds loads cleanly");
    REQUIRE((keys.changes() == 0), "loadPreset resets change counter");
    REQUIRE((keys.intents("Alt+C") == std::vector{Intent::Copy} &&
             keys.intents("Ctrl+P") == std::vector{Intent::Paste} && keys.intents("Ctrl+U").empty() &&
             keys.intents("Enter") == std::vector{Intent::Submit}),
            "preset overrides listed intents and keeps unlisted defaults");

    REQUIRE((!keys.loadPreset(io, "broken.toml")), "preset with unknown intent fails");
    REQUIRE((keys.intents("Alt+C") == std::vector{Intent::Copy}), "failed preset keeps existing bindings");

    keys.edit("cut", "Alt+X");
    REQUIRE((keys.changes() == 1), "editing after loadPreset increments changes");
    io.write("saved.toml", keys.capture());

    KeyBindings reloaded;
    REQUIRE((reloaded.loadPreset(io, "saved.toml")), "captured CLI preset reloads");
    REQUIRE((reloaded.intents("Alt+C") == std::vector{Intent::Copy} &&
             reloaded.intents("Alt+X") == std::vector{Intent::Cut} && reloaded.intents("Ctrl+U").empty()),
            "captured edits round-trip");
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
