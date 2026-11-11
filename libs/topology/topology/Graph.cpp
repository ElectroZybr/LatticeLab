#include "Graph.hpp"

#include <algorithm>
#include <limits>
#include <queue>

#include <lattice-tools/Exception.hpp>

namespace Topology {

namespace {

using Error = Lattice::Exception<Graph>;
constexpr double Infinity = std::numeric_limits<double>::infinity();

}

Graph::Graph(std::string self) : self_(std::move(self)) {}

void Graph::requireDomain(DomainId domain) const {
    if (domain >= domains_.size() || !domains_[domain].alive) throw Error("no domain {}", domain);
}
void Graph::requireEdge(EdgeId edge) const {
    if (edge >= edges_.size() || !edges_[edge].alive) throw Error("no edge {}", edge);
}
void Graph::requireResource(ResourceId resource) const {
    if (resource >= resources_.size()) throw Error("no resource {}", resource);
}

void Graph::requireExecutor(ExecutorId executor) const {
    if (executor >= executors_.size() || !executors_[executor].alive) throw Error("no executor {}", executor);
}

void Graph::requireEnds(DomainId from, DomainId to, const Cost& cost) const {
    for (const auto [ends, domain] : {std::pair{&cost.send, from}, std::pair{&cost.recv, to}})
        for (const auto executor : *ends) {
            requireExecutor(executor);
            if (executors_[executor].executor.domain != domain)
                throw Error("executor '{}' is not of domain {}", executors_[executor].executor.name, domain);
        }
}

void Graph::touch(DomainId domain) {
    if (domains_[domain].name.node == self_) ++version_;
}

DomainId Graph::domain(const DomainName& name) {
    if (auto found = byName_.find(key(name)); found != byName_.end()) return found->second;
    const auto id = DomainId(domains_.size());
    domains_.push_back({name});
    outgoing_.emplace_back();
    byName_.emplace(key(name), id);
    touch(id);
    return id;
}

std::optional<DomainId> Graph::find(const DomainName& name) const {
    const auto found = byName_.find(key(name));
    return found == byName_.end() ? std::nullopt : std::optional{found->second};
}

const DomainName& Graph::name(DomainId domain) const {
    requireDomain(domain);
    return domains_[domain].name;
}

void Graph::remove(DomainId domain) {
    requireDomain(domain);
    touch(domain);
    domains_[domain].alive = false;
    byName_.erase(key(domains_[domain].name));
    for (auto& state : executors_)
        if (state.executor.domain == domain) state.alive = false;
    for (EdgeId id = 0; id < edges_.size(); ++id) {
        auto& state = edges_[id];
        if (!state.alive || (state.edge.from != domain && state.edge.to != domain)) continue;
        state.alive = false;
        touch(state.edge.from);
        std::erase(outgoing_[state.edge.from], id);
    }
}

std::vector<DomainId> Graph::domains() const {
    std::vector<DomainId> result;
    for (DomainId id = 0; id < domains_.size(); ++id)
        if (domains_[id].alive) result.push_back(id);
    return result;
}

ResourceId Graph::resource(const std::string& name, double bandwidth) {
    for (ResourceId id = 0; id < resources_.size(); ++id)
        if (resources_[id].name == name) {
            if (bandwidth > 0) setBandwidth(id, bandwidth);
            return id;
        }
    resources_.push_back({name, bandwidth});
    return ResourceId(resources_.size() - 1);
}

void Graph::setBandwidth(ResourceId resource, double bandwidth) {
    requireResource(resource);
    if (resources_[resource].bandwidth == bandwidth) return;
    resources_[resource].bandwidth = bandwidth;
    // The own piece tells the bandwidth of the resources its edges use and of its own by name.
    if (resources_[resource].name.starts_with(self_ + "/")) return void(++version_);
    for (const auto& state : edges_)
        if (state.alive && domains_[state.edge.from].name.node == self_ &&
            std::ranges::contains(state.edge.cost.resources, resource))
            return void(++version_);
}

ExecutorId Graph::executor(DomainId domain, const std::string& name, uint32_t slots, bool cpu) {
    requireDomain(domain);
    if (slots == 0) throw Error("executor '{}' needs a slot", name);
    if (const auto found = findExecutor(domain, name)) {
        auto& executor = executors_[*found].executor;
        if (executor.slots == slots && executor.cpu == cpu) return *found;
        executor.slots = slots;
        executor.cpu = cpu;
        touch(domain);
        return *found;
    }
    executors_.push_back({{domain, name, slots, cpu}});
    touch(domain);
    return ExecutorId(executors_.size() - 1);
}

const Executor& Graph::executorAt(ExecutorId executor) const {
    requireExecutor(executor);
    return executors_[executor].executor;
}

std::vector<ExecutorId> Graph::executors(DomainId domain) const {
    requireDomain(domain);
    std::vector<ExecutorId> result;
    for (ExecutorId id = 0; id < executors_.size(); ++id)
        if (executors_[id].alive && executors_[id].executor.domain == domain) result.push_back(id);
    return result;
}

std::optional<ExecutorId> Graph::findExecutor(DomainId domain, const std::string& name) const {
    for (ExecutorId id = 0; id < executors_.size(); ++id)
        if (executors_[id].alive && executors_[id].executor.domain == domain && executors_[id].executor.name == name)
            return id;
    return std::nullopt;
}

void Graph::removeExecutor(ExecutorId executor) {
    executors_[executor].alive = false;
    touch(executors_[executor].executor.domain);
    for (auto& state : edges_)
        if (state.alive && (std::erase(state.edge.cost.send, executor) + std::erase(state.edge.cost.recv, executor)))
            touch(state.edge.from);
}

EdgeId Graph::edge(DomainId from, DomainId to, Cost cost) {
    requireDomain(from);
    requireDomain(to);
    if (!(cost.bandwidth > 0)) throw Error("an edge needs a bandwidth above zero");
    for (const auto resource : cost.resources) requireResource(resource);
    requireEnds(from, to, cost);
    const auto id = EdgeId(edges_.size());
    edges_.push_back({{from, to, std::move(cost)}});
    outgoing_[from].push_back(id);
    touch(from);
    return id;
}

const Edge& Graph::edgeAt(EdgeId edge) const {
    requireEdge(edge);
    return edges_[edge].edge;
}

void Graph::setCost(EdgeId edge, Cost cost) {
    requireEdge(edge);
    if (!(cost.bandwidth > 0)) throw Error("an edge needs a bandwidth above zero");
    for (const auto resource : cost.resources) requireResource(resource);
    requireEnds(edges_[edge].edge.from, edges_[edge].edge.to, cost);
    edges_[edge].edge.cost = std::move(cost);
    touch(edges_[edge].edge.from);
}

void Graph::setMeasured(EdgeId edge, Measured measured) {
    requireEdge(edge);
    if (measured.bandwidth && !(*measured.bandwidth > 0)) throw Error("a measured bandwidth must be above zero");
    if (edges_[edge].edge.measured == measured) return;
    edges_[edge].edge.measured = measured;
    touch(edges_[edge].edge.from);
}

void Graph::setUsable(EdgeId edge, bool usable) {
    requireEdge(edge);
    edges_[edge].edge.usable = usable;
    touch(edges_[edge].edge.from);
}

void Graph::removeEdge(EdgeId edge) {
    requireEdge(edge);
    edges_[edge].alive = false;
    std::erase(outgoing_[edges_[edge].edge.from], edge);
    touch(edges_[edge].edge.from);
}

std::vector<EdgeId> Graph::edges() const {
    std::vector<EdgeId> result;
    for (EdgeId id = 0; id < edges_.size(); ++id)
        if (edges_[id].alive) result.push_back(id);
    return result;
}

Route Graph::route(DomainId from, DomainId to, uint64_t bytes, const Segments& owner) const {
    requireDomain(from);
    requireDomain(to);
    if (from == to) return {{}, {}, true};
    const auto count = domains_.size();
    std::vector<double> time(count, Infinity);
    std::vector<std::optional<EdgeId>> via(count);
    // A domain of another node reached through its owner's segment, not through an edge here.
    std::vector<std::optional<Route>> entered(count);
    using Item = std::pair<double, DomainId>;
    std::priority_queue<Item, std::vector<Item>, std::greater<>> queue;
    time[from] = 0;
    queue.push({0, from});
    const auto& source = domains_[from].name;
    if (owner && source.node != self_)
        for (DomainId exit = 0; exit < count; ++exit) {
            if (exit == from || !domains_[exit].alive || domains_[exit].name.node != source.node) continue;
            auto segment = owner(source, domains_[exit].name, bytes);
            if (!segment || !segment->found || segment->time.count() >= time[exit]) continue;
            time[exit] = segment->time.count();
            entered[exit] = std::move(segment);
            queue.push({time[exit], exit});
        }
    while (!queue.empty()) {
        const auto [at, domain] = queue.top();
        queue.pop();
        if (at > time[domain]) continue;
        for (const auto id : outgoing_[domain]) {
            const auto& state = edges_[id];
            if (!state.alive || !state.edge.usable || !domains_[state.edge.to].alive) continue;
            const auto next = at + state.edge.time(bytes).count();
            if (next >= time[state.edge.to]) continue;
            time[state.edge.to] = next;
            via[state.edge.to] = id;
            entered[state.edge.to].reset();
            queue.push({next, state.edge.to});
        }
    }

    double best = time[to];
    DomainId end = to;
    std::optional<Route> tail;
    const auto& target = domains_[to].name;
    if (owner && target.node != self_)
        for (DomainId entry = 0; entry < count; ++entry) {
            if (entry == to || !domains_[entry].alive || domains_[entry].name.node != target.node ||
                time[entry] == Infinity)
                continue;
            auto segment = owner(domains_[entry].name, target, bytes);
            if (!segment || !segment->found || time[entry] + segment->time.count() >= best) continue;
            best = time[entry] + segment->time.count();
            end = entry;
            tail = std::move(segment);
        }
    if (best == Infinity) return {};
    // Edge ids of an owner's segment belong to its graph, not to this one.
    for (auto* segment : {&tail})
        if (*segment)
            for (auto& hop : (*segment)->hops) hop.edge.reset();
    for (auto& segment : entered)
        if (segment)
            for (auto& hop : segment->hops) hop.edge.reset();

    Route result{{}, Seconds{best}, true};
    for (auto domain = end; via[domain];) {
        const auto& edge = edges_[*via[domain]].edge;
        result.hops.push_back({domains_[edge.from].name, domains_[edge.to].name, *via[domain], edge.time(bytes)});
        domain = edge.from;
        if (!via[domain] && entered[domain])
            result.hops.insert(result.hops.end(), entered[domain]->hops.rbegin(), entered[domain]->hops.rend());
    }
    if (!via[end] && entered[end])
        result.hops.insert(result.hops.end(), entered[end]->hops.rbegin(), entered[end]->hops.rend());
    std::ranges::reverse(result.hops);
    if (tail) result.hops.insert(result.hops.end(), tail->hops.begin(), tail->hops.end());
    return result;
}

// Transfers move hop after hop; a hop first waits its latency, then moves its bytes at a rate shared
// with the transfers on the same edge and on each resource of it. An executor with more operations
// than slots slows each of them by slots / operations.
Estimate Graph::estimate(std::span<const Movement> movements, std::span<const Work> works) const {
    struct State {
        size_t hop = 0;
        double latency = 0;
        double bytes = 0;
        double fixed = 0;
        bool data = false;
        bool done = false;
    };
    for (const auto& work : works) requireExecutor(work.executor);
    Estimate result;
    result.finish.assign(movements.size() + works.size(), Seconds{});
    std::vector<State> states(movements.size());
    std::vector<double> left(works.size());
    for (size_t index = 0; index < works.size(); ++index) left[index] = works[index].duration.count();
    const auto begin = [&](size_t index) {
        auto& state = states[index];
        const auto& route = movements[index].route;
        if (state.hop >= route.hops.size()) return void(state.done = true);
        const auto& hop = route.hops[state.hop];
        state = {.hop = state.hop};
        if (!hop.edge) return void(state.fixed = hop.time.count());
        state.latency = edgeAt(*hop.edge).latency().count();
        state.bytes = double(movements[index].bytes);
        state.data = state.latency <= 0;
    };
    for (size_t index = 0; index < movements.size(); ++index) {
        if (!movements[index].route.found) {
            states[index].done = true;
            result.finish[index] = Seconds{Infinity};
            continue;
        }
        begin(index);
    }

    double now = 0;
    std::vector<int> onEdge(edges_.size()), onResource(resources_.size()), onExecutor(executors_.size());
    std::vector<double> rate(movements.size());
    const auto share = [&](ExecutorId executor) {
        return std::min(1.0, double(executors_[executor].executor.slots) / onExecutor[executor]);
    };
    while (std::ranges::any_of(states, [](const State& state) { return !state.done; }) ||
           std::ranges::any_of(left, [](double time) { return time > 0; })) {
        std::ranges::fill(onEdge, 0);
        std::ranges::fill(onResource, 0);
        std::ranges::fill(onExecutor, 0);
        for (size_t index = 0; index < works.size(); ++index)
            if (left[index] > 0) ++onExecutor[works[index].executor];
        const auto edgeOf = [&](size_t index) { return *movements[index].route.hops[states[index].hop].edge; };
        const auto moving = [&](size_t index) {
            return !states[index].done && states[index].fixed == 0 && states[index].data;
        };
        for (size_t index = 0; index < states.size(); ++index) {
            if (!moving(index)) continue;
            const auto& edge = edges_[edgeOf(index)].edge;
            ++onEdge[edgeOf(index)];
            for (const auto resource : edge.cost.resources) ++onResource[resource];
            for (const auto* ends : {&edge.cost.send, &edge.cost.recv})
                for (const auto executor : *ends) ++onExecutor[executor];
        }
        double step = Infinity;
        for (size_t index = 0; index < works.size(); ++index)
            if (left[index] > 0) step = std::min(step, left[index] / share(works[index].executor));
        for (size_t index = 0; index < states.size(); ++index) {
            auto& state = states[index];
            if (state.done) continue;
            if (state.fixed > 0) {
                step = std::min(step, state.fixed);
                continue;
            }
            if (!state.data) {
                step = std::min(step, state.latency);
                continue;
            }
            const auto& edge = edges_[edgeOf(index)].edge;
            rate[index] = edge.bandwidth() / onEdge[edgeOf(index)];
            for (const auto resource : edge.cost.resources)
                if (resources_[resource].bandwidth > 0)
                    rate[index] = std::min(rate[index], resources_[resource].bandwidth / onResource[resource]);
            for (const auto* ends : {&edge.cost.send, &edge.cost.recv})
                for (const auto executor : *ends)
                    rate[index] = std::min(rate[index], edge.bandwidth() * share(executor));
            step = std::min(step, state.bytes / rate[index]);
        }
        now += step;
        const auto tolerance = std::max(step, now) * 1e-12;
        for (size_t index = 0; index < works.size(); ++index) {
            if (left[index] <= 0) continue;
            left[index] -= step * share(works[index].executor);
            if (left[index] > tolerance) continue;
            left[index] = 0;
            result.finish[movements.size() + index] = Seconds{now};
        }
        for (size_t index = 0; index < states.size(); ++index) {
            auto& state = states[index];
            if (state.done) continue;
            bool next = false;
            if (state.fixed > 0) {
                state.fixed -= step;
                next = state.fixed <= tolerance;
            } else if (!state.data) {
                state.latency -= step;
                if (state.latency <= tolerance) state.data = true;
                next = state.data && state.bytes <= 0;
            } else {
                state.bytes -= rate[index] * step;
                next = state.bytes <= rate[index] * tolerance;
            }
            if (!next) continue;
            ++state.hop;
            begin(index);
            if (state.done) result.finish[index] = Seconds{now};
        }
    }
    for (const auto finish : result.finish)
        if (finish.count() != Infinity) result.total = std::max(result.total, finish);
    return result;
}

Summary Graph::summary() const {
    Summary result{.node = self_, .version = version_};
    std::vector<bool> named(resources_.size());
    for (const auto& state : domains_)
        if (state.alive && state.name.node == self_) result.devices.push_back(state.name.device);
    for (const auto& state : executors_) {
        const auto& [domain, name, slots, cpu] = state.executor;
        if (state.alive && domains_[domain].name.node == self_)
            result.executors.push_back({domains_[domain].name.device, name, slots, cpu});
    }
    const auto names = [&](const std::vector<ExecutorId>& executors) {
        std::vector<std::string> result;
        for (const auto executor : executors) result.push_back(executors_[executor].executor.name);
        return result;
    };
    for (const auto& state : edges_) {
        if (!state.alive) continue;
        const auto& from = domains_[state.edge.from].name;
        const auto& to = domains_[state.edge.to].name;
        if (from.node != self_) continue;
        Summary::Link link{from.device,
                           to,
                           state.edge.cost,
                           state.edge.measured,
                           {},
                           names(state.edge.cost.send),
                           names(state.edge.cost.recv)};
        link.cost.resources.clear();
        link.cost.send.clear();
        link.cost.recv.clear();
        for (const auto resource : state.edge.cost.resources) {
            link.resources.push_back(resources_[resource].name);
            if (!named[resource])
                result.resources.push_back({resources_[resource].name, resources_[resource].bandwidth});
            named[resource] = true;
        }
        result.links.push_back(std::move(link));
    }
    for (size_t resource = 0; resource < resources_.size(); ++resource)
        if (!named[resource] && resources_[resource].name.starts_with(self_ + "/"))
            result.resources.push_back({resources_[resource].name, resources_[resource].bandwidth});
    return result;
}

bool Graph::apply(const Summary& summary) {
    if (summary.node == self_) throw Error("this graph's own node '{}' is not told by a summary", self_);
    if (auto known = told_.find(summary.node); known != told_.end() && summary.version <= known->second) return false;
    told_[summary.node] = summary.version;
    for (DomainId id = 0; id < domains_.size(); ++id) {
        if (!domains_[id].alive || domains_[id].name.node != summary.node) continue;
        if (!std::ranges::contains(summary.devices, domains_[id].name.device)) {
            remove(id);
            continue;
        }
        // Its edges are replaced; edges into it from other nodes stay.
        for (const auto edge : std::vector{outgoing_[id]}) removeEdge(edge);
        for (ExecutorId executor = 0; executor < executors_.size(); ++executor) {
            const auto& state = executors_[executor];
            if (state.alive && state.executor.domain == id &&
                std::ranges::none_of(summary.executors, [&](const Summary::Executor& told) {
                    return told.device == domains_[id].name.device && told.name == state.executor.name;
                }))
                removeExecutor(executor);
        }
    }
    // `node/name` is that node's to tell: the others only name it.
    const auto told = [&](const Summary::Resource& resource) {
        const auto slash = resource.name.find('/');
        return slash == std::string::npos || resource.name.compare(0, slash, summary.node) == 0 ? resource.bandwidth
                                                                                                : 0.0;
    };
    for (const auto& resource : summary.resources) this->resource(resource.name, told(resource));
    for (const auto& device : summary.devices) domain({summary.node, device});
    for (const auto& told : summary.executors)
        executor(domain({summary.node, told.device}), told.name, told.slots, told.cpu);
    // An executor at the far end not told yet waits for its node's piece; this node's own are not made up.
    const auto ends = [&](DomainId domain, const std::vector<std::string>& names) {
        std::vector<ExecutorId> result;
        for (const auto& name : names)
            if (const auto found = findExecutor(domain, name))
                result.push_back(*found);
            else if (domains_[domain].name.node != self_)
                result.push_back(executor(domain, name));
        return result;
    };
    for (const auto& link : summary.links) {
        auto cost = link.cost;
        cost.resources.clear();
        const auto from = domain({summary.node, link.from}), to = domain(link.to);
        cost.send = ends(from, link.send);
        cost.recv = ends(to, link.recv);
        for (const auto& name : link.resources)
            cost.resources.push_back(resource(name, [&] {
                for (const auto& known : summary.resources)
                    if (known.name == name) return told(known);
                return 0.0;
            }()));
        setMeasured(edge(from, to, std::move(cost)), link.measured);
    }
    return true;
}

void Graph::forget(const std::string& node) {
    if (node == self_) throw Error("this graph's own node '{}' is not forgotten", self_);
    told_.erase(node);
    for (DomainId id = 0; id < domains_.size(); ++id)
        if (domains_[id].alive && domains_[id].name.node == node) remove(id);
}

}
