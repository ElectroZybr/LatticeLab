#pragma once

// The adapter of the OS: shareable GPU buffers and fences. Included only by Buffers.cpp.
#if defined(__linux__)
#include "Gbm.hpp"
#else
#include "Unsupported.hpp"
#endif
