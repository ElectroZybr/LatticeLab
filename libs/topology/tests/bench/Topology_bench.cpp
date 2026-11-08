#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <cmath>
#include <topology/Graph.hpp>

// A cluster of N domains: nodes of a host and three GPUs, a bus per node, a network card per node
// and links to the next two nodes. The cost of a route from the first GPU to the last one and of
// estimating 16 movements at once — what rebuilding a step program pays.
namespace {
using namespace std::chrono_literals;
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;

// The input; `result` — the estimated time an implementation gives back, checked against the reference.
struct Cluster {
    size_t domains = 0;
    double result = 0;
};

Cluster generate(size_t n) { return {n}; }

struct Built : Lattice::Fixture {
    using Input = Cluster;
    static constexpr bool Reuse = true;
    Topology::Graph graph{"node0"};
    std::vector<Topology::DomainId> gpus;
    std::vector<Topology::Movement> movements;
    size_t domains = 0;
    double out = 0;

    explicit Built(const Input& input) : domains(input.domains) {
        const size_t nodes = std::max<size_t>(2, input.domains / 4);
        std::vector<Topology::DomainId> hosts;
        for (size_t node = 0; node < nodes; ++node) {
            const auto name = "node" + std::to_string(node);
            const auto host = graph.domain({name, "cpu0"});
            hosts.push_back(host);
            const auto bus = graph.resource(name + "/pcie", 24e9);
            for (int gpu = 0; gpu < 3; ++gpu) {
                const auto device = graph.domain({name, "gpu" + std::to_string(gpu)});
                gpus.push_back(device);
                graph.edge(host, device, {.latency = 10us, .bandwidth = 12e9, .resources = {bus}});
                graph.edge(device, host, {.latency = 10us, .bandwidth = 12e9, .resources = {bus}});
            }
            graph.resource(name + "/nic", 25e9);
        }
        for (size_t node = 0; node < nodes; ++node)
            for (size_t step : {size_t{1}, size_t{2}}) {
                const auto other = (node + step) % nodes;
                const auto nic = *graph.find({"node" + std::to_string(node), "cpu0"});
                const auto resource = graph.resource("node" + std::to_string(node) + "/nic", 25e9);
                graph.edge(nic, hosts[other], {.latency = 2us, .bandwidth = 25e9, .resources = {resource}});
            }
        for (size_t i = 0; i < 16; ++i) {
            const auto from = gpus[(i * 7) % gpus.size()];
            const auto to = gpus[(i * 13 + gpus.size() / 2) % gpus.size()];
            movements.push_back({graph.route(from, to, 64 << 20), 64 << 20});
        }
    }
};

bool same(const Cluster& expected, const Cluster& actual) {
    return std::abs(expected.result - actual.result) <= 1e-12 + 1e-9 * expected.result;
}

}
BENCH_GROUP(Topology) { bench.config.sizes = {16, 64, 256, 1024}; }

BENCH_WORK(Topology, Route, Cluster, "route of 64 MiB from the first GPU to the last one, N domains") {
    work.input(generate);
    work.check(same);
    work.reference("dijkstra");
}
BENCH_IMPLEMENTATION(Topology, Route, "dijkstra", Built) {
    impl.output([](Built& d) { return Cluster{d.domains, d.out}; });
    impl.measure([](Built& d, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        d.out = d.graph.route(d.gpus.front(), d.gpus.back(), 64 << 20).time.count();
    });
}

BENCH_WORK(Topology, Estimate, Cluster, "16 routes of 64 MiB at once sharing buses and cards, N domains") {
    work.input(generate);
    work.check(same);
    work.reference("events");
}
BENCH_IMPLEMENTATION(Topology, Estimate, "events", Built) {
    impl.output([](Built& d) { return Cluster{d.domains, d.out}; });
    impl.measure([](Built& d, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        d.out = d.graph.estimate(d.movements).total.count();
    });
}
int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
