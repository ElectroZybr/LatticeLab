#include <Lattice/kernel/Runtime.hpp>
#include <lattice-logger/Logger.hpp>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <vector>
#include <string_view>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {
int runTests(int argc, char** argv) {
    std::vector<char*> args{const_cast<char*>(LTEST)};
    for (int i = 2; i < argc; ++i) args.push_back(argv[i]);
    args.push_back(nullptr);
#ifdef _WIN32
    const auto result = _spawnv(_P_WAIT, LTEST, args.data());
    if (result != -1) return static_cast<int>(result);
#else
    execv(LTEST, args.data());
#endif
    std::cerr << Lattice::TextFormatter::format("<err>Cannot launch ltest: {}</>", std::strerror(errno)).render()
              << '\n';
    return 2;
}
}

int runApplication(int argc, char** argv) {
    if (argc > 1 && (std::string_view(argv[1]) == "-t" || std::string_view(argv[1]) == "--tests"))
        return runTests(argc, argv);
    Lattice::Runtime runtime;
    return runtime.run(argc, argv);
}

int main(int argc, char** argv) { return runApplication(argc, argv); }

#if defined(_WIN32)
#include <windows.h>

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) { return runApplication(__argc, __argv); }
#endif
