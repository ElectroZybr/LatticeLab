#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "CommandList.hpp"
#include "Resources.hpp"
#include "Types.hpp"

namespace Wgpu {

class Timer;

/// A compute entry point with everything it needs to run: the layout of group 0 and the
/// workgroup size are read from the shader, the bind group is rebuilt only when the buffers change.
class Kernel final {
public:
    Kernel(Device& device, ShaderDesc shader, std::string entry = "main");
    /// The shader of a file, named by the file.
    Kernel(Device& device, const std::filesystem::path& file, std::string entry = "main");
    ~Kernel();
    Kernel(const Kernel&) = delete;
    Kernel& operator=(const Kernel&) = delete;

    /// Records `count` invocations with `buffers` bound to group 0; a pass named by the
    /// entry (the shader's label for "main"), timed when there is a timer.
    void record(CommandList& commands, uint64_t count, std::span<const Binding> buffers, Timer* timer = nullptr);

    Device& device() const noexcept;
    uint32_t workgroupSize() const noexcept { return workgroup_; }
    std::span<const LayoutEntry> entries() const noexcept { return entries_; }

private:
    struct State;
    std::vector<LayoutEntry> entries_;
    uint32_t workgroup_;
    std::string label_;
    std::unique_ptr<State> state_;
};

/// The group-0 buffers a WGSL source declares, in binding order: `var<uniform>`,
/// `var<storage, read>`, `var<storage, read_write>`.
std::vector<LayoutEntry> computeBindings(const std::string& source);
/// The x workgroup size of the entry point `entry`: a number or a `const` of the source.
uint32_t workgroupSize(const std::string& source, const std::string& entry);

}
