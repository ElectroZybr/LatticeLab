#include "ShapeSource.hpp"

#include <cstring>
#include <type_traits>

#include <glm/vec4.hpp>
#include <lattice-tools/Exception.hpp>

namespace Geometry {

namespace {

struct Header {
    glm::vec4 origin; // w: stack depth of the program
    glm::vec4 size;
    glm::uvec4 periodic;
};

static_assert(sizeof(Header) == 48 && sizeof(Header) % alignof(Instruction) == 0);
static_assert(std::is_trivially_copyable_v<Instruction>);

}

uint64_t PublishedShape::bytes(const Program& program) {
    return sizeof(Header) + program.code.size() * sizeof(Instruction);
}

void PublishedShape::encode(std::span<std::byte> out, const Space& space, const Program& program) {
    if (out.size() != bytes(program))
        throw Lattice::Exception<PublishedShape>("{} bytes for geometry block of {}", out.size(), bytes(program));
    const Header header{
        .origin = glm::vec4(space.origin(), float(program.depth)),
        .size = glm::vec4(space.size(), 0.0f),
        .periodic = glm::uvec4(glm::uvec3(space.periodic()), 0u),
    };
    std::memcpy(out.data(), &header, sizeof(header));
    if (!program.code.empty())
        std::memcpy(out.data() + sizeof(header), program.code.data(), program.code.size() * sizeof(Instruction));
}

PublishedShape PublishedShape::decode(std::span<const std::byte> in) {
    if (in.size() < sizeof(Header) || (in.size() - sizeof(Header)) % sizeof(Instruction))
        throw Lattice::Exception<PublishedShape>("{} bytes are not a geometry block", in.size());
    Header header;
    std::memcpy(&header, in.data(), sizeof(header));
    Program program;
    program.depth = uint32_t(header.origin.w);
    program.code.resize((in.size() - sizeof(Header)) / sizeof(Instruction));
    if (!program.code.empty())
        std::memcpy(program.code.data(), in.data() + sizeof(header), program.code.size() * sizeof(Instruction));
    return {Space(glm::vec3(header.origin), glm::vec3(header.size), glm::bvec3(glm::uvec3(header.periodic))),
            std::move(program)};
}

}
