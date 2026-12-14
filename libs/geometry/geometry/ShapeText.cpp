#include "ShapeText.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <optional>
#include <variant>

#include <lattice-tools/Charconv.hpp>
#include <lattice-tools/Exception.hpp>

namespace Geometry {
namespace {

// One function of the language: its arguments ('s' — a shape, 'n' — a number) and how it builds.
struct Function {
    std::string_view name;
    std::string_view signature;
    std::string_view arguments;
    Shape (*build)(std::vector<Shape>& shapes, const std::vector<float>& numbers);
};

glm::quat degrees(float x, float y, float z) { return glm::quat(glm::radians(glm::vec3(x, y, z))); }

Shape boxOf(std::vector<Shape>&, const std::vector<float>& n) { return Shape::box(glm::vec3(n[0], n[1], n[2]) * 0.5f); }

const std::array<Function, 16> Functions{{
    {"sphere", "sphere(r)", "n", [](auto&, const auto& n) { return Shape::sphere(n[0]); }},
    {"cube", "cube(a)", "n", [](auto&, const auto& n) { return Shape::box(glm::vec3(n[0] * 0.5f)); }},
    {"box", "box(x, y, z)", "nnn", boxOf},
    {"rectangle", "rectangle(x, y, z)", "nnn", boxOf},
    {"cylinder", "cylinder(r, h)", "nn", [](auto&, const auto& n) { return Shape::cylinder(n[0], n[1] * 0.5f); }},
    {"capsule", "capsule(r, l)", "nn",
     [](auto&, const auto& n) { return Shape::capsule({0.0f, -n[1] * 0.5f, 0.0f}, {0.0f, n[1] * 0.5f, 0.0f}, n[0]); }},
    {"halfspace", "halfspace(nx, ny, nz, d)", "nnnn",
     [](auto&, const auto& n) { return Shape::halfSpace({n[0], n[1], n[2]}, n[3]); }},
    {"smooth", "smooth(a, b, k)", "ssn",
     [](auto& s, const auto& n) { return Shape::smoothUnion(std::move(s[0]), std::move(s[1]), n[0]); }},
    {"rounded", "rounded(a, r)", "sn", [](auto& s, const auto& n) { return std::move(s[0]).rounded(n[0]); }},
    {"inflated", "inflated(a, r)", "sn", [](auto& s, const auto& n) { return std::move(s[0]).inflated(n[0]); }},
    {"shell", "shell(a, t)", "sn", [](auto& s, const auto& n) { return std::move(s[0]).shell(n[0] * 0.5f); }},
    {"move", "move(a, x, y, z)", "snnn",
     [](auto& s, const auto& n) { return std::move(s[0]).translated({n[0], n[1], n[2]}); }},
    {"rotate", "rotate(a, x, y, z)", "snnn",
     [](auto& s, const auto& n) { return std::move(s[0]).rotated(degrees(n[0], n[1], n[2])); }},
    {"scale", "scale(a, k)", "sn", [](auto& s, const auto& n) { return std::move(s[0]).scaled(n[0]); }},
    {"tube", "tube(r)", "n", [](auto&, const auto& n) { return Shape::infiniteCylinder(n[0]); }},
    {"periodic", "periodic(a, x, y, z)", "snnn",
     [](auto& s, const auto& n) { return std::move(s[0]).periodic({n[0], n[1], n[2]}); }},
}};

std::array<std::string_view, Functions.size()> signatures() {
    std::array<std::string_view, Functions.size()> result;
    std::ranges::transform(Functions, result.begin(), &Function::signature);
    return result;
}

size_t editDistance(std::string_view a, std::string_view b) {
    std::vector<size_t> row(b.size() + 1);
    for (size_t j = 0; j <= b.size(); ++j) row[j] = j;
    for (size_t i = 1; i <= a.size(); ++i) {
        size_t diagonal = row[0];
        row[0] = i;
        for (size_t j = 1; j <= b.size(); ++j) {
            const size_t up = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, diagonal + (a[i - 1] == b[j - 1] ? 0 : 1)});
            diagonal = up;
        }
    }
    return row[b.size()];
}

struct Failure { ShapeError error; };

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    Shape parse() {
        skip();
        if (at_ == text_.size()) fail("empty shape", at_, at_, names());
        Shape shape = sum();
        skip();
        if (at_ != text_.size()) fail(std::format("unexpected '{}'", text_[at_]), at_, at_ + 1, {"+", "-", "&"});
        return shape;
    }

private:
    std::string_view text_;
    size_t at_ = 0;

    [[noreturn]] static void fail(std::string message, size_t begin, size_t end,
                                  std::vector<std::string> expected = {}) {
        throw Failure{{std::move(message), begin, end, std::move(expected)}};
    }

    static std::vector<std::string> names() {
        std::vector<std::string> result;
        for (const auto& function : Functions) result.emplace_back(function.name);
        return result;
    }

    void skip() {
        while (at_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[at_]))) ++at_;
    }

    bool take(char symbol) {
        skip();
        if (at_ < text_.size() && text_[at_] == symbol) {
            ++at_;
            return true;
        }
        return false;
    }

    Shape sum() {
        skip();
        const size_t begin = at_;
        Shape shape = product();
        while (true) {
            if (take('+'))
                shape = combine(begin, [&] { return std::move(shape) | product(); });
            else if (take('-'))
                shape = combine(begin, [&] { return std::move(shape) - product(); });
            else
                return shape;
        }
    }

    Shape product() {
        skip();
        const size_t begin = at_;
        Shape shape = atom();
        while (take('&')) shape = combine(begin, [&] { return std::move(shape) & atom(); });
        return shape;
    }

    // An operator the shapes refuse (a periodic operand): the fault is the whole expression so far.
    template<class Build>
    Shape combine(size_t begin, Build build) {
        try {
            return build();
        } catch (const Lattice::ExceptionBase& error) { fail(error.what(), begin, at_); }
    }

    Shape atom() {
        skip();
        const size_t begin = at_;
        if (take('(')) {
            Shape shape = sum();
            if (!take(')')) fail("expected ')'", at_, at_ + (at_ < text_.size()), {")"});
            return shape;
        }
        if (at_ < text_.size() && std::isalpha(static_cast<unsigned char>(text_[at_]))) return call();
        if (at_ < text_.size() &&
            (std::isdigit(static_cast<unsigned char>(text_[at_])) || text_[at_] == '-' || text_[at_] == '.'))
            fail("expected a shape, not a number", begin, numberEnd(), names());
        fail(at_ == text_.size() ? std::string("expected a shape")
                                 : std::format("expected a shape, not '{}'", text_[at_]),
             begin, at_ + (at_ < text_.size()), names());
    }

    size_t numberEnd() const {
        size_t end = at_;
        while (end < text_.size() && (std::isalnum(static_cast<unsigned char>(text_[end])) || text_[end] == '.' ||
                                      text_[end] == '-' || text_[end] == '+'))
            ++end;
        return end;
    }

    Shape call() {
        const size_t begin = at_;
        while (at_ < text_.size() && (std::isalnum(static_cast<unsigned char>(text_[at_])) || text_[at_] == '_')) ++at_;
        const std::string_view name = text_.substr(begin, at_ - begin);
        const auto found = std::ranges::find(Functions, name, &Function::name);
        if (found == Functions.end()) {
            auto expected = names();
            std::ranges::stable_sort(expected, {}, [&](const std::string& other) { return editDistance(name, other); });
            // The message reads `expected` before it is moved into the error.
            std::string message = editDistance(name, expected.front()) <= 2
                                      ? std::format("unknown shape '{}'; did you mean '{}'?", name, expected.front())
                                      : std::format("unknown shape '{}'", name);
            fail(std::move(message), begin, at_, std::move(expected));
        }
        const Function& function = *found;
        if (!take('('))
            fail(std::format("expected '(': {}", function.signature), at_, at_ + (at_ < text_.size()), {"("});

        std::vector<Shape> shapes;
        std::vector<float> numbers;
        for (size_t index = 0; index < function.arguments.size(); ++index) {
            if (index != 0 && !take(',')) {
                skip();
                fail(std::format("{} needs {} arguments", function.signature, function.arguments.size()), at_,
                     at_ + (at_ < text_.size()), {","});
            }
            if (function.arguments[index] == 's')
                shapes.push_back(sum());
            else
                numbers.push_back(number(function));
        }
        if (!take(')')) {
            skip();
            fail(at_ < text_.size() && text_[at_] == ','
                     ? std::format("{} takes {} arguments", function.signature, function.arguments.size())
                     : std::format("expected ')': {}", function.signature),
                 at_, at_ + (at_ < text_.size()), {")"});
        }
        try {
            return function.build(shapes, numbers);
        } catch (const Lattice::ExceptionBase& error) {
            fail(std::format("{}: {}", function.signature, error.what()), begin, at_);
        }
    }

    float number(const Function& function) {
        skip();
        const size_t begin = at_;
        size_t end = at_;
        if (end < text_.size() && (text_[end] == '-' || text_[end] == '+')) ++end;
        while (end < text_.size() &&
               (std::isdigit(static_cast<unsigned char>(text_[end])) || text_[end] == '.' || text_[end] == 'e' ||
                text_[end] == 'E' ||
                ((text_[end] == '-' || text_[end] == '+') && (text_[end - 1] == 'e' || text_[end - 1] == 'E'))))
            ++end;
        float value = 0.0f;
        const char* first = text_.data() + begin + (begin < text_.size() && text_[begin] == '+');
        const auto [last, error] = Lattice::fromChars(first, text_.data() + end, value);
        if (end == begin || error != std::errc{} || last != text_.data() + end) {
            size_t bad = begin;
            while (bad < text_.size() && !std::isspace(static_cast<unsigned char>(text_[bad])) && text_[bad] != ',' &&
                   text_[bad] != ')')
                ++bad;
            fail(std::format("expected a number: {}", function.signature), begin,
                 std::max(bad, begin + (begin < text_.size())));
        }
        at_ = end;
        return value;
    }
};

}

std::expected<Shape, ShapeError> parseShape(std::string_view text) {
    try {
        return Parser{text}.parse();
    } catch (const Failure& failure) { return std::unexpected(failure.error); }
}

std::span<const std::string_view> shapeSignatures() {
    static const auto all = signatures();
    return all;
}

}
