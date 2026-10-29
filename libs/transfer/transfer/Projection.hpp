#pragma once

#include "Types.hpp"
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace Transfer {

/// A piece of a Dataset for a reader: byte ranges of the source layout (columns, rows of a
/// column), laid out one after another at the reader. A version of the projection has the
/// source's Stamp; its layout is the parts packed, with a schema of its own. Changes of the
/// source reach the reader only where they fall into the parts.
class Projection {
public:
    /// Parts in source order, disjoint, non-empty; checked against a source extent on use.
    explicit Projection(std::vector<ByteRange> parts);

    std::span<const ByteRange> parts() const noexcept { return parts_; }
    std::uint64_t bytes() const noexcept { return bytes_; }
    /// The reader's layout for a source layout: the parts packed, the source's alignment.
    Layout layout(const Layout& source) const;
    /// Ranges of the source that fall into the parts, split at part boundaries; still in
    /// source coordinates.
    std::vector<ByteRange> select(std::span<const ByteRange> source) const;
    /// Where a source range inside one part lands at the reader.
    std::uint64_t place(ByteRange source) const;
    /// Source ranges inside the parts, at their places at the reader.
    std::vector<ByteRange> placed(std::span<const ByteRange> source) const;
    bool operator==(const Projection&) const = default;

private:
    std::vector<ByteRange> parts_;
    std::vector<std::uint64_t> starts_; // reader offset of each part
    std::uint64_t bytes_{};
};

/// The projection a reader wants of each layout of the source: fixed, or a rule from the
/// source layout (the offsets of columns move when a table grows or gains a column). Empty —
/// the whole version. Called by the reader's Link in its context; the last result is kept.
class Projector {
public:
    using Rule = std::function<Projection(const Layout& source)>;
    Projector() = default;
    Projector(Projection fixed) : fixed_(std::move(fixed)) {}
    Projector(Rule rule) : rule_(std::move(rule)) {}
    explicit operator bool() const noexcept { return fixed_ || rule_; }
    /// The projection of `source`; null for the whole version.
    const Projection* operator()(const Layout& source) const {
        if (fixed_) return &*fixed_;
        if (!rule_) return nullptr;
        if (!last_ || last_->first != source) last_.emplace(source, rule_(source));
        return &last_->second;
    }

private:
    std::optional<Projection> fixed_;
    Rule rule_;
    mutable std::optional<std::pair<Layout, Projection>> last_;
};

}
