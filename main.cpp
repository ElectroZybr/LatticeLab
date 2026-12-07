#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/Runtime.hpp>
#include <lattice-sysinfo/SystemInfo.hpp>

int runApplication(int argc, char** argv) {
    Lattice::SystemInfo::setProgramVersion(BUILD_VERSION);
    Lattice::Runtime runtime;
    runtime.bootstrap("StdIo");

    std::vector<char*> forwarded;
    forwarded.reserve(argc);
    if (argc > 0) forwarded.push_back(argv[0]);

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--user" || arg == "-u") {
            if (i + 1 >= argc) {
                runtime.reportException(Lattice::Exception<Lattice::Runtime>("missing profile for {}", arg));
                return 1;
            }
            runtime.bootstrapArg(argv[++i]);
        } else if (arg.starts_with("--user=")) {
            runtime.bootstrapArg(std::string(arg.substr(7)));
        } else {
            forwarded.push_back(argv[i]);
        }
    }

    return runtime.run(static_cast<int>(forwarded.size()), forwarded.data());
}

int main(int argc, char** argv) { return runApplication(argc, argv); }

#if defined(_WIN32)
#include <windows.h>

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) { return runApplication(__argc, __argv); }
#endif
