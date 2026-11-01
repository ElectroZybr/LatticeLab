#include "Kernel.hpp"

#include <algorithm>
#include <lattice-tools/Exception.hpp>
#include <regex>

#include "ComputePass.hpp"
#include "ShaderFile.hpp"

namespace Wgpu {
namespace {
using Error = Lattice::Exception<Kernel>;

bool sameBuffers(std::span<const Binding> a, std::span<const WGPUBuffer> natives, std::span<const Binding> b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].binding != b[i].binding || natives[i] != b[i].buffer->native() || a[i].offset != b[i].offset ||
            a[i].size != b[i].size)
            return false;
    return true;
}
}

std::vector<LayoutEntry> computeBindings(const std::string& source) {
    static const std::regex declaration{
        R"(@group\(\s*(\d+)\s*\)\s*@binding\(\s*(\d+)\s*\)\s*var\s*<\s*(uniform|storage)\s*(?:,\s*(read|read_write)\s*)?>)"};
    std::vector<LayoutEntry> entries;
    for (std::sregex_iterator it{source.begin(), source.end(), declaration}, end; it != end; ++it) {
        const auto& match = *it;
        if (std::stoul(match[1]) != 0) throw Error("binding of group {}: a kernel binds group 0 only", match[1].str());
        const auto type = match[3] == "uniform"      ? BindingType::Uniform
                          : match[4] == "read_write" ? BindingType::Storage
                                                     : BindingType::ReadOnlyStorage;
        entries.push_back(
            {.binding = uint32_t(std::stoul(match[2])), .type = type, .visibility = ShaderStage::Compute});
    }
    std::ranges::sort(entries, {}, &LayoutEntry::binding);
    if (std::ranges::adjacent_find(entries, {}, &LayoutEntry::binding) != entries.end())
        throw Error("two declarations of one binding");
    return entries;
}

uint32_t workgroupSize(const std::string& source, const std::string& entry) {
    const std::regex size{R"(@workgroup_size\(\s*(\w+)[^)]*\)\s*fn\s+)" + entry + R"(\s*\()"};
    std::smatch match;
    if (!std::regex_search(source, match, size)) throw Error("no compute entry point '{}'", entry);
    const auto value = match[1].str();
    if (std::isdigit(uint8_t(value.front()))) return uint32_t(std::stoul(value));
    const std::regex constant{"const\\s+" + value + R"(\s*(?::\s*\w+\s*)?=\s*(\d+)u?\s*;)"};
    if (!std::regex_search(source, match, constant))
        throw Error("workgroup size '{}' is not a const of the shader", value);
    return uint32_t(std::stoul(match[1].str()));
}

struct Kernel::State {
    State(Device& device, const ShaderDesc& desc, const std::string& entry, std::span<const LayoutEntry> entries)
        : shader(device, desc), layout(device, entries, desc.label),
          pipeline(device, shader, {.layouts = {&layout}, .entry = entry, .label = desc.label + "/" + entry}) {}
    Shader shader;
    BindingLayout layout;
    ComputePipeline pipeline;
    std::unique_ptr<BindingSet> set;
    std::vector<Binding> bound;
    std::vector<WGPUBuffer> natives; // a buffer object may get a new native buffer: compare those
};

Kernel::Kernel(Device& device, ShaderDesc shader, std::string entry)
    : entries_(computeBindings(shader.source)), workgroup_(Wgpu::workgroupSize(shader.source, entry)),
      label_(entry == "main" ? shader.label : entry) {
    const auto errors = errorCount();
    state_ = std::make_unique<State>(device, shader, entry, entries_);
    if (errorCount() != errors)
        throw Error("{}: the GPU rejected the shader or pipeline (see the WGPU error above)", label_);
}

Kernel::Kernel(Device& device, const std::filesystem::path& file, std::string entry)
    : Kernel(device, {.source = readShader(file), .label = file.stem().string()}, std::move(entry)) {}

Kernel::~Kernel() = default;

Device& Kernel::device() const noexcept { return state_->pipeline.device(); }

void Kernel::record(CommandList& commands, uint64_t count, std::span<const Binding> buffers, Timer* timer) {
    if (!count) return;
    if (buffers.size() != entries_.size())
        throw Error("{}: {} buffers for {} bindings", label_, buffers.size(), entries_.size());
    auto& state = *state_;
    if (!state.set || !sameBuffers(state.bound, state.natives, buffers)) {
        state.set.reset();
        state.set = std::make_unique<BindingSet>(device(), state.layout, buffers);
        state.bound.assign(buffers.begin(), buffers.end());
        state.natives.clear();
        for (const auto& binding : buffers) state.natives.push_back(binding.buffer->native());
    }
    ComputePass pass{commands, label_, timer};
    pass.setPipeline(state.pipeline);
    pass.setBindings(0, *state.set);
    pass.dispatchCovering(count, workgroup_);
}

}
