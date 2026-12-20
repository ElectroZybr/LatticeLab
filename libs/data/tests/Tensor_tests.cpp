#include <lattice-test/Tests.hpp>
#include <data/Cpu.hpp>
#include <data/Tensor.hpp>
#include <transfercpu/Domain.hpp>

#include <array>
#include <numeric>
#include <vector>

namespace {

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

template<class F>
bool rejects(F&& action) {
    try {
        action();
    } catch (const Lattice::ExceptionBase&) { return true; }
    return false;
}

TEST(Data_tensor_slices_keep_strides, Lattice::Fixture) {
    std::vector<int> values(2 * 3 * 4);
    std::iota(values.begin(), values.end(), 0);
    Data::TensorView<int, 3> t{std::span{values}, {2, 3, 4}};
    REQUIRE((t(1, 2, 3) == 23 && t.strides() == std::array<size_t, 3>{12, 4, 1}));
    auto row = t[1][2];
    REQUIRE(row.extent(0) == 4 && row[3] == 23);
    auto middle = t.slice(2, 1, 2); // columns 1..2 of every row: strided
    REQUIRE((middle.shape() == std::array<size_t, 3>{2, 3, 2} && middle(1, 0, 1) == 14));
    REQUIRE(!middle.contiguous() && rejects([&] { middle.values(); }));
    auto plane = t.slice(0, 1, 1);
    REQUIRE(plane.contiguous() && plane.values().front() == 12 && plane.values().size() == 12);
    middle(0, 0, 0) = -1;
    REQUIRE(values[1] == -1, "a slice writes through to the owner");
    REQUIRE(rejects([&] { t.slice(1, 2, 2); }) && rejects([&] { t.slice(3, 0, 0); }));
    REQUIRE(t.slice(1, 3, 0).size() == 0, "an empty slice at the end is valid");
    REQUIRE(rejects([&] { Data::TensorView<int, 2>{std::span{values}, {5, 5}}; }), "values must fill the shape");
}

TEST(Data_tensor_resource_and_delivered_shape, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Data::Tensor<float, 2> tensor{Transfer::DatasetId{61, 1}, {3, 2}};
    auto write = tensor.write(host);
    auto view = Data::Cpu::write<float, 2>(*write, tensor.shape());
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 2; ++j) view(i, j) = float(10 * i + j);
    auto snapshot = tensor.publish(std::move(*write));
    REQUIRE((Data::Cpu::read<float, 2>(*tensor.read(), tensor.shape())(2, 1) == 21.f));
    REQUIRE((Data::Cpu::read<float, 2>(snapshot.read(), {2, 3})(1, 0) == 11.f),
            "the reader's shape interprets the same elements");
    REQUIRE(rejects([&] { (void)Data::Cpu::read<float, 2>(snapshot.read(), {4, 2}); }), "a shape of another size");

    tensor.relayout({4, 2});
    REQUIRE((tensor.shape() == std::array<size_t, 2>{4, 2} && tensor.size() == 8));
    auto resized = tensor.write(host);
    REQUIRE((Data::Cpu::write<float, 2>(*resized, tensor.shape()).size() == 8));
    tensor.publish(std::move(*resized));
    tensor.close();
}

} // namespace
