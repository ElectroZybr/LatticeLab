#include "BoundaryMesher.hpp"

#include <algorithm>
#include <cmath>
#include <span>
#include <geometry/ShapeSource.hpp>
#include <lattice-tools/Exception.hpp>
#include <transfer-cpu/Storage.hpp>
#include "BrepMesh.hpp"
#include "ImplicitSurface.hpp"

BoundaryMesher::BoundaryMesher(Transfer::Input* input, GpuMesh& mesh, uint32_t resolution)
    : resolution(resolution), input_(input), mesh_(mesh), builtVersion_(0), builtResolution_(resolution) {}

BoundaryMesher::~BoundaryMesher() = default;

void BoundaryMesher::set(const Geometry::Space& space, Geometry::Program program) {
    space_ = space;
    program_ = std::move(program);
    ++version_;
}

bool BoundaryMesher::update() {
    if (input_)
        if (const auto latest = input_->latest(); latest && latest->stamp() != arrived_) {
            auto published = Geometry::PublishedShape::decode(Transfer::Cpu::map(*latest));
            set(published.space, std::move(published.program));
            arrived_ = latest->stamp();
        }
    if (version_ == builtVersion_ && resolution == builtResolution_) return false;
    build();
    return true;
}

void BoundaryMesher::build() {
    if (!resolution) throw Lattice::Exception<BoundaryMesher>("resolution must be positive");
    if (!space_) {
        mesh_.setIndexCount(0);
        mesh_.setEdgeCount(0);
        builtVersion_ = version_;
        builtResolution_ = resolution;
        return;
    }
    const auto size = space_->size();
    const double tolerance = std::max({size.x, size.y, size.z}) / std::pow(double(resolution), 2);
    if (auto data = Brep::mesh(program_, *space_, tolerance)) {
        mesh_.upload(*data);
        implicit_.reset();
    } else {
        const auto edges = Brep::curves(program_, *space_, tolerance);
        if (!implicit_) implicit_ = std::make_unique<ImplicitSurface>(mesh_.device(), mesh_);
        implicit_->build(*space_, program_, resolution);
        mesh_.reserveEdges(edges.size() * sizeof(MeshEdge));
        if (!edges.empty()) mesh_.device().writeBuffer(*mesh_.edges(), 0, std::as_bytes(std::span(edges)));
        mesh_.setEdgeCount(uint32_t(edges.size()));
    }
    builtVersion_ = version_;
    builtResolution_ = resolution;
}
