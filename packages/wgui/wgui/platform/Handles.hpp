#pragma once

// The local socket of HandleChannel on this OS. Included only from HandleChannel.cpp.
#if defined(__linux__)
#include "UnixHandles.hpp"
#else
#include "NoHandles.hpp"
#endif
