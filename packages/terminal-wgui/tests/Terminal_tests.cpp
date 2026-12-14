#include <lattice-test/Tests.hpp>

#include <chrono>
#include <string>
#include <thread>

#include <terminal-wgui/PtySession.hpp>

using namespace std::chrono_literals;

namespace {

template<class Predicate>
bool eventually(Predicate&& predicate, std::chrono::milliseconds limit = 5000ms) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(10ms);
    }
    return predicate();
}

}

TEST(TerminalWgui_PtyRunsCommandsAndCapturesSnapshot, Lattice::Fixture) {
    TerminalWgui::PtySession session;
#ifdef _WIN32
    session.shell = "cmd.exe";
#else
    session.shell = "/bin/sh";
#endif
    session.resize(100, 30);
    CHECK(session.cols == 100);
    CHECK(session.rows == 30);
    CHECK(!session.closed());

#ifdef _WIN32
    session.write("echo hello_pty_test\r\n");
    session.write("exit 7\r\n");
#else
    session.write("printf 'hello_pty_test\\n'\n");
    session.write("exit 7\n");
#endif

    std::string accumulated;
    REQUIRE(eventually([&] {
        accumulated += session.read();
        return accumulated.find("hello_pty_test") != std::string::npos && session.closed();
    }));

    CHECK(session.exitCode() == 7);
    CHECK(session.snapshot().find("hello_pty_test") != std::string::npos);

    session.restart();
    CHECK(!session.closed());
    CHECK(session.snapshot().empty());

#ifdef _WIN32
    session.write("echo restarted_pty_test\r\n");
    session.write("exit 0\r\n");
#else
    session.write("printf 'restarted_pty_test\\n'\n");
    session.write("exit 0\n");
#endif

    std::string restarted;
    REQUIRE(eventually([&] {
        restarted += session.read();
        return restarted.find("restarted_pty_test") != std::string::npos && session.closed();
    }));
    CHECK(session.exitCode() == 0);
}

TEST(TerminalWgui_PtyRunsDirectCommandWithArgs, Lattice::Fixture) {
    TerminalWgui::PtySession session;
#ifdef _WIN32
    session.command = "cmd.exe";
    session.args = {Lattice::Value{"/C"}, Lattice::Value{"echo arg_ok:hello_world"}};
    const std::string expected = "arg_ok:hello_world";
#else
    session.command = "/bin/sh";
    session.args = {Lattice::Value{"-c"}, Lattice::Value{"printf 'arg_ok:%s\\n' \"$1\""}, Lattice::Value{"sh"},
                    Lattice::Value{"hello world"}};
    const std::string expected = "arg_ok:hello world";
#endif
    session.title = "Custom Title";
    session.resize(100, 30);

    std::string output;
    REQUIRE(eventually([&] {
        output += session.read();
        return output.find(expected) != std::string::npos && session.closed();
    }));
    CHECK(session.exitCode() == 0);

    session.restart();
    std::string restarted;
    REQUIRE(eventually([&] {
        restarted += session.read();
        return restarted.find(expected) != std::string::npos && session.closed();
    }));
    CHECK(session.exitCode() == 0);
}
