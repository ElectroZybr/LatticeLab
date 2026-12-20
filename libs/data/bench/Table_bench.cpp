#include <lbm-runner/Benchmarks.hpp>
#include <data/Table.hpp>
#include <data/TableAdapter.hpp>
#include <transfercpu/Domain.hpp>

#include <algorithm>
#include <cstring>
#include <vector>

namespace {

using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Trace;

struct WindowInput { size_t windowRows; };

struct Pos {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "x"; };
    struct Y { using type = float; static constexpr std::string_view name = "y"; };
    struct Z { using type = float; static constexpr std::string_view name = "z"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};
struct Vel {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "vx"; };
    struct Y { using type = float; static constexpr std::string_view name = "vy"; };
    struct Z { using type = float; static constexpr std::string_view name = "vz"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};
struct Force {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "fx"; };
    struct Y { using type = float; static constexpr std::string_view name = "fy"; };
    struct Z { using type = float; static constexpr std::string_view name = "fz"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};
struct InvMass { using type = float; };
struct DataId {
    using type = uint32_t;
    static constexpr std::string_view name = "DataId";
};

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

struct FourPartTable : Lattice::Fixture {
    using Input = WindowInput;
    static constexpr bool Reuse = true;

    explicit FourPartTable(const Input& input)
        : window(input.windowRows), table({.parts = 4, .capacity = 256}), adapter(table, host) {
        table.add<Pos>({.buffers = 4});
        table.add<Vel>({.buffers = 2});
        table.add<Force>({.buffers = 3});
        table.add<InvMass>({.buffers = 2});
        table.add<DataId>({.buffers = 4});
        for (size_t part = 0; part < 4; ++part) {
            table.setRows(part, 250);
            initPart(part, 250);
        }
        binaryOut.resize(window * 11 * sizeof(float));
    }

    ~FourPartTable() { table.close(); }

    void initPart(size_t part, size_t n) {
        auto writeFloatField = [&](auto tag, float base) {
            using Tag = decltype(tag);
            auto& versions = table.field<Tag>(part);
            auto lease = versions.write(host);
            const auto& schema = table.schema(table.id<Tag>());
            const auto view = Data::Cpu::columns(*lease, schema);
            view.setRows(n);
            for (size_t c = 0; c < schema.columns.size(); ++c) {
                auto col = view.template column<float>(c);
                for (size_t r = 0; r < n; ++r) col[r] = base + float(r + c);
            }
            versions.publish(std::move(*lease));
        };
        writeFloatField(Pos{}, float(part));
        writeFloatField(Vel{}, 0.1f);
        writeFloatField(Force{}, 0.0f);
        writeFloatField(InvMass{}, 1.0f);
        auto& ids = table.field<DataId>(part);
        auto lease = ids.write(host);
        const auto view = Data::Cpu::columns(*lease, table.schema(table.id<DataId>()));
        view.setRows(n);
        std::ranges::fill(view.column<uint32_t>(0), uint32_t(part));
        ids.publish(std::move(*lease));
    }

    size_t readRawBinary(size_t first, size_t count) {
        const size_t fieldsCount = 5;
        const Data::Table::FieldId ids[fieldsCount]{table.id<Pos>(), table.id<Vel>(), table.id<Force>(),
                                                    table.id<InvMass>(), table.id<DataId>()};
        size_t partOffset = 0, outRow = 0;
        const size_t end = first + count;
        for (size_t part = 0; part < table.count() && partOffset < end; ++part) {
            const size_t partRows = table.rows(part);
            const size_t partEnd = partOffset + partRows;
            if (partEnd > first) {
                const size_t from = std::max(first, partOffset) - partOffset;
                const size_t to = std::min(end, partEnd) - partOffset;
                const size_t n = to - from;
                size_t colOffset = 0;
                for (const auto fid : ids) {
                    const auto latest = table.field(fid, part).source().latest();
                    if (!latest) continue;
                    const auto lease = latest->read();
                    const auto& schema = table.schema(fid);
                    const auto view = Data::Cpu::columns(lease, schema);
                    for (size_t c = 0; c < schema.columns.size(); ++c) {
                        const size_t elem = schema.columns[c].type.size;
                        std::byte* dst = binaryOut.data() + ((colOffset + c) * count + outRow) * elem;
                        std::memcpy(dst, view.element(c, from), n * elem);
                    }
                    colOffset += schema.columns.size();
                }
                outRow += n;
            }
            partOffset = partEnd;
        }
        return outRow * 11;
    }

    size_t window;
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Data::Table table;
    Data::TableAdapter adapter;
    std::vector<std::byte> binaryOut;
};

} // namespace

BENCH_GROUP(TableWindow) { bench.config.sizes = {40, 200}; }

BENCH_WORK(TableWindow, Read, WindowInput, "read a window of N rows x 11 columns across a 4-part Data::Table") {
    work.input([](size_t n) { return WindowInput{n}; });
}

BENCH_IMPLEMENTATION(TableWindow, Read, "raw_binary", FourPartTable) {
    impl.measure([](FourPartTable& s, Trace& trace) {
        auto span = trace.span(Phase::Execute);
        return s.readRawBinary(100, s.window);
    });
}

BENCH_IMPLEMENTATION(TableWindow, Read, "adapter_values", FourPartTable) {
    impl.measure([](FourPartTable& s, Trace& trace) {
        auto span = trace.span(Phase::Execute);
        return s.adapter.readRows({.firstRow = 100, .rowCount = s.window}).size();
    });
}
