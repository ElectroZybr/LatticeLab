#include <Lattice/kernel/Runtime.hpp>
#include <lattice-sysinfo/SystemInfo.hpp>

int runApplication(int argc, char** argv) {
    Lattice::SystemInfo::setProgramVersion(BUILD_VERSION);
    Lattice::Runtime runtime;
    return runtime.run(argc, argv);
}

int main(int argc, char** argv) { return runApplication(argc, argv); }

#if defined(_WIN32)
#include <windows.h>

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) { return runApplication(__argc, __argv); }
#endif
