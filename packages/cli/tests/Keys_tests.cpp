#include <lattice-test/Tests.hpp>
// Keys, their bindings and the input line, without a terminal.
#include <deque>
#include <string>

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

TEST(Keys_bindIntents, Lattice::Fixture) {
    using Adapter = Lattice::ParamAdapter<KeyList>;
    KeyBindings keys;
    REQUIRE((keys.intents("Ctrl+C") == std::vector{Intent::Copy}), "Ctrl+C only copies");
    REQUIRE(
        (Adapter::get(keys.keys(Intent::DeleteWordBack)).get<std::string>() == "Ctrl+Backspace, Ctrl+W, Alt+Backspace"),
        "a list reads as one line");
    Adapter::set(keys.keys(Intent::Copy), Lattice::Value{std::string("ctrl+shift+c, F5")});
    Adapter::set(keys.keys(Intent::Paste), Lattice::Value{Lattice::Array{Lattice::Value{std::string("Ctrl+P")}}});
    Adapter::set(keys.keys(Intent::Clear), Lattice::Value{std::string("")});
    REQUIRE((keys.intents("Ctrl+C").empty() && keys.intents("F5") == std::vector{Intent::Copy}), "rebound from a line");
    REQUIRE((keys.intents("Ctrl+P") == std::vector{Intent::Paste} && keys.intents("Ctrl+U").empty()),
            "from a list; empty unbinds");
    bool refused = false;
    try {
        Adapter::set(keys.keys(Intent::Cut), Lattice::Value{std::string("Ctrl+X, Ctrl+Nope")});
    } catch (const std::exception&) { refused = true; }
    REQUIRE((refused && keys.intents("Ctrl+X") == std::vector{Intent::Cut}), "a wrong key changes nothing");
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
