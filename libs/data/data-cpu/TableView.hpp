#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include <data-cpu/Cpu.hpp>
#include <data/Input.hpp>
#include <data/Table.hpp>
#include <lattice-tools/Color.hpp>
#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TableAPI.hpp>

namespace Data::Cpu {

inline Lattice::TableType tableTypeOf(const TypeDesc& d) noexcept {
    if (d.is<float>()) return Lattice::tableType<float>();
    if (d.is<double>()) return Lattice::tableType<double>();
    if (d.is<uint32_t>()) return Lattice::tableType<uint32_t>();
    if (d.is<int32_t>()) return Lattice::tableType<int32_t>();
    if (d.is<int64_t>()) return Lattice::tableType<int64_t>();
    if (d.is<uint64_t>()) return Lattice::tableType<uint64_t>();
    if (d.is<uint8_t>()) return Lattice::tableType<uint8_t>();
    if (d.is<bool>()) return Lattice::tableType<bool>();
    if (d.is<Lattice::Rgba8>()) return Lattice::tableType<Lattice::Rgba8>();
    if (d.is<std::array<char, 8>>()) return Lattice::tableType<std::array<char, 8>>();
    return {.name = d.name, .size = d.size, .alignment = d.alignment};
}

/// Read-only проекция многочастной `Data::Table` в контракт `Lattice::Table`:
/// склеивает активные части по окну `[firstRow, count)` и добавляет колонку `part`.
/// CPU-части читаются напрямую (zero-copy); GPU/удалённые части лениво доставляются в `host`
/// через неблокирующий `Data::FieldInput` только пока таблицу читают.
class TableView final : public Lattice::Table {
public:
    using DataTable = Data::Table;
    using FieldId = Data::Table::FieldId;

    TableView(DataTable& table, Transfer::DomainAPI& host) : table_(table), host_(host) {}
    ~TableView() override { close(); }
    TableView(const TableView&) = delete;
    TableView& operator=(const TableView&) = delete;

    void close() {
        closed_ = true;
        for (auto& [_, in] : inputs_) in->close();
        for (auto& in : retiring_) in->close();
    }

    bool idle() const {
        for (const auto& [_, in] : inputs_)
            if (!in->idle()) return false;
        for (const auto& in : retiring_)
            if (!in->idle()) return false;
        return true;
    }

    /// Освобождает ленивые `FieldInput`, если таблицу не читали дольше `maxIdle` или часть вернулась на host.
    void trim(std::chrono::seconds maxIdle = std::chrono::seconds(2)) {
        const bool stale = !inputs_.empty() && std::chrono::steady_clock::now() - lastRead_ > maxIdle;
        const auto hostDomain = host_.provider().domain();
        for (auto it = inputs_.begin(); it != inputs_.end();) {
            const auto latest = table_.field(it->first.first, it->first.second).source().latest();
            const bool backOnHost = !latest || latest->domain() == hostDomain;
            if (stale || backOnHost) {
                it->second->close();
                retiring_.push_back(std::move(it->second));
                it = inputs_.erase(it);
            } else {
                ++it;
            }
        }
        std::erase_if(retiring_, [](const auto& in) { return in->idle(); });
    }

    size_t rows() const noexcept override {
        try {
            touch();
            size_t total = 0;
            for (const size_t n : collectPartRows()) total += n;
            return total;
        } catch (...) { return 0; }
    }

    size_t columns() const noexcept override {
        size_t total = 1; // колонка "part"
        for (const auto fid : table_.fields()) total += table_.schema(fid).columns.size();
        return total;
    }

    Lattice::ColumnView column(size_t index) const override {
        const size_t totalRows = rows();
        if (index == 0) return Lattice::ColumnView::computed<uint32_t>("part", totalRows);
        const auto [fid, localCol] = locateColumn(index);
        const auto& col = table_.schema(fid).columns[localCol];
        return Lattice::ColumnView::computed(col.name, tableTypeOf(col.type), totalRows);
    }

    bool columnReadable(size_t index) const override {
        if (index == 0) return true;
        const auto [fid, localCol] = locateColumn(index);
        return tableTypeOf(table_.schema(fid).columns[localCol].type).read != nullptr;
    }

    uint64_t stamp() const noexcept override {
        try {
            touch();
            return computeStamp(collectPartRows());
        } catch (...) { return 0; }
    }

    Lattice::Value cell(size_t column, size_t row) const override {
        touch();
        const auto [part, localRow] = locateRow(row, collectPartRows());
        if (column == 0) return Lattice::Value{int64_t(part)};
        const auto [fid, localCol] = locateColumn(column);
        const auto& col = table_.schema(fid).columns[localCol];
        const auto type = tableTypeOf(col.type);
        if (!type.read) throw Lattice::Exception<Lattice::Table>("Column '{}' has no value form", col.name);
        const auto lease = acquire(fid, part);
        if (!lease) return Lattice::Value{};
        const auto view = lease->view();
        return localRow < view.rows() ? type.read(view.element(localCol, localRow)) : Lattice::Value{};
    }

    Lattice::Array readRows(Lattice::TableWindow win) const override {
        touch();
        const auto partRows = collectPartRows();
        const auto slices = buildSlices(win, partRows);
        const size_t totalCols = columns();
        const size_t beginCol = std::min(totalCols, win.firstCol);
        const size_t colCount = std::min(totalCols - beginCol, win.colCount);

        std::vector<Lattice::Array> rows(slices.rowCount, Lattice::Array(colCount));
        if (slices.rowCount > 0 && colCount > 0) {
            for (size_t c = 0; c < colCount; ++c) fillColumnValues(beginCol + c, c, slices.items, rows);
        }
        Lattice::Array result;
        result.reserve(rows.size());
        for (auto& row : rows) result.push_back(Lattice::Value{std::move(row)});
        return result;
    }

    bool readBinaryWindow(Lattice::TableWindow win, std::vector<std::byte>& out, uint64_t& stampOut) const override {
        touch();
        const auto partRows = collectPartRows();
        const uint64_t cur = computeStamp(partRows);
        if (cur != 0 && stampOut == cur) {
            out.clear();
            return true;
        }
        const auto slices = buildSlices(win, partRows);
        const size_t totalCols = columns();
        const size_t beginCol = std::min(totalCols, win.firstCol);
        const size_t colCount = std::min(totalCols - beginCol, win.colCount);

        std::vector<Lattice::BinaryColumnType> kinds;
        kinds.reserve(colCount);
        for (size_t c = 0; c < colCount; ++c) {
            const auto type = columnTableType(beginCol + c);
            if (type.read != nullptr && type.binaryType == Lattice::BinaryColumnType::Null) {
                out.clear();
                return false;
            }
            kinds.push_back(type.read != nullptr ? type.binaryType : Lattice::BinaryColumnType::Null);
        }

        Lattice::BinaryTableWriter writer(out);
        writer.begin(slices.totalRows, slices.beginRow, slices.rowCount, totalCols, beginCol, kinds);
        if (slices.rowCount > 0) {
            for (size_t c = 0; c < colCount; ++c)
                encodeBinaryColumn(beginCol + c, slices.items, slices.rowCount, writer, out);
        }
        stampOut = cur;
        return true;
    }

private:
    struct VersionLease {
        std::optional<Transfer::ReadLease> owned;
        std::optional<FieldInput::Version> input;
        std::shared_ptr<const FieldSchema> schema;
        Columns<const std::byte> view() const {
            return input ? Data::Cpu::columns(*input->lease(), input->schema()) : Data::Cpu::columns(*owned, *schema);
        }
        Transfer::Stamp stamp() const { return input ? input->stamp() : owned->stamp(); }
    };

    struct Slice { size_t part = 0, from = 0, count = 0, outRow = 0; };

    struct WindowSlices {
        size_t totalRows = 0, beginRow = 0, rowCount = 0;
        std::vector<Slice> items;
    };

    void touch() const noexcept { lastRead_ = std::chrono::steady_clock::now(); }

    std::pair<FieldId, size_t> locateColumn(size_t index) const {
        if (index == 0) throw Lattice::Exception<Lattice::Table>("Column 0 is synthetic 'part'");
        size_t cursor = 1;
        for (const auto fid : table_.fields()) {
            const size_t n = table_.schema(fid).columns.size();
            if (index < cursor + n) return {fid, index - cursor};
            cursor += n;
        }
        throw Lattice::Exception<Lattice::Table>("Column {} out of range [0, {})", index, cursor);
    }

    Lattice::TableType columnTableType(size_t index) const {
        if (index == 0) return Lattice::tableType<uint32_t>();
        const auto [fid, localCol] = locateColumn(index);
        return tableTypeOf(table_.schema(fid).columns[localCol].type);
    }

    std::optional<VersionLease> acquire(FieldId fid, size_t part) const {
        const auto latest = table_.field(fid, part).source().latest();
        if (!latest) return std::nullopt;
        if (latest->domain() == host_.provider().domain()) {
            auto lease = latest->read();
            auto schema = table_.schemas(fid)->find(lease.storage().layout().schema);
            if (!schema) return std::nullopt;
            return VersionLease{.owned = std::move(lease), .schema = std::move(schema)};
        }
        if (closed_) return std::nullopt;
        auto& input = ensureInput(fid, part);
        auto version = input.read();
        if (!version) return std::nullopt;
        return VersionLease{.input = std::move(version)};
    }

    FieldInput& ensureInput(FieldId fid, size_t part) const {
        const std::pair key{fid, part};
        if (const auto it = inputs_.find(key); it != inputs_.end()) return *it->second;
        auto in = std::make_unique<FieldInput>(table_, fid, part, host_);
        auto& ref = *in;
        inputs_.emplace(key, std::move(in));
        return ref;
    }

    std::vector<size_t> collectPartRows() const {
        std::vector<size_t> counts(table_.count(), 0);
        const auto fields = table_.fields();
        if (fields.empty()) return counts;
        for (size_t part = 0; part < counts.size(); ++part) {
            if (const auto lease = acquire(fields.front(), part)) counts[part] = lease->view().rows();
        }
        return counts;
    }

    std::pair<size_t, size_t> locateRow(size_t row, const std::vector<size_t>& partRows) const {
        size_t offset = 0;
        for (size_t part = 0; part < partRows.size(); ++part) {
            if (row < offset + partRows[part]) return {part, row - offset};
            offset += partRows[part];
        }
        throw Lattice::Exception<Lattice::Table>("Row {} out of range [0, {})", row, offset);
    }

    static WindowSlices buildSlices(Lattice::TableWindow win, const std::vector<size_t>& partRows) {
        WindowSlices res;
        for (const size_t n : partRows) res.totalRows += n;
        res.beginRow = std::min(res.totalRows, win.firstRow);
        res.rowCount = std::min(res.totalRows - res.beginRow, win.rowCount);
        const size_t endRow = res.beginRow + res.rowCount;
        size_t partOff = 0, outRow = 0;
        for (size_t part = 0; part < partRows.size() && partOff < endRow; ++part) {
            const size_t partEnd = partOff + partRows[part];
            if (partEnd > res.beginRow) {
                const size_t from = std::max(res.beginRow, partOff) - partOff;
                const size_t n = std::min(endRow, partEnd) - partOff - from;
                res.items.push_back({part, from, n, outRow});
                outRow += n;
            }
            partOff = partEnd;
        }
        return res;
    }

    uint64_t computeStamp(const std::vector<size_t>& partRows) const {
        uint64_t h = 14695981039346656037ull;
        const auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
        const auto fields = table_.fields();
        for (size_t part = 0; part < partRows.size(); ++part) {
            mix(partRows[part]);
            if (partRows[part] == 0) continue;
            for (const auto fid : fields) {
                if (const auto lease = acquire(fid, part)) {
                    const auto s = lease->stamp();
                    mix(s.version.epoch);
                    mix(s.version.revision);
                } else {
                    mix(0);
                }
            }
        }
        return h == 0 ? 1 : h;
    }

    void fillColumnValues(size_t absCol, size_t outCol, const std::vector<Slice>& slices,
                          std::vector<Lattice::Array>& rows) const {
        if (absCol == 0) {
            for (const auto& s : slices)
                for (size_t i = 0; i < s.count; ++i) rows[s.outRow + i][outCol] = Lattice::Value{int64_t(s.part)};
            return;
        }
        const auto [fid, localCol] = locateColumn(absCol);
        const auto type = tableTypeOf(table_.schema(fid).columns[localCol].type);
        if (!type.read) return;
        for (const auto& s : slices) {
            const auto lease = acquire(fid, s.part);
            if (!lease) continue;
            const auto view = lease->view();
            const size_t avail = s.from < view.rows() ? std::min(s.count, view.rows() - s.from) : 0;
            for (size_t i = 0; i < avail; ++i)
                rows[s.outRow + i][outCol] = type.read(view.element(localCol, s.from + i));
        }
    }

    void encodeBinaryColumn(size_t absCol, const std::vector<Slice>& slices, size_t rowCount,
                            Lattice::BinaryTableWriter& writer, std::vector<std::byte>& out) const {
        if (absCol == 0) {
            std::vector<uint32_t> parts(rowCount, 0);
            for (const auto& s : slices) std::fill_n(parts.data() + s.outRow, s.count, uint32_t(s.part));
            writer.writeScalar<uint32_t>(rowCount, [&](size_t i) { return parts[i]; });
            return;
        }
        const auto [fid, localCol] = locateColumn(absCol);
        const auto type = tableTypeOf(table_.schema(fid).columns[localCol].type);
        if (!type.encodeBinary) return;

        // Быстрый путь: окно целиком в одной части и данные доставлены — без промежуточного буфера.
        if (slices.size() == 1) {
            if (const auto lease = acquire(fid, slices.front().part)) {
                const auto view = lease->view();
                if (slices.front().from + slices.front().count <= view.rows()) {
                    type.encodeBinary(view.element(localCol, 0), type.size, slices.front().from, slices.front().count,
                                      out);
                    return;
                }
            }
        }

        std::vector<std::byte> tmp(rowCount * type.size, std::byte{0});
        for (const auto& s : slices) {
            const auto lease = acquire(fid, s.part);
            if (!lease) continue;
            const auto view = lease->view();
            const size_t copy = s.from < view.rows() ? std::min(s.count, view.rows() - s.from) : 0;
            if (copy > 0)
                std::memcpy(tmp.data() + s.outRow * type.size, view.element(localCol, s.from), copy * type.size);
        }
        type.encodeBinary(tmp.data(), type.size, 0, rowCount, out);
    }

    DataTable& table_;
    Transfer::DomainAPI& host_;
    bool closed_ = false;
    mutable std::chrono::steady_clock::time_point lastRead_{};
    mutable std::map<std::pair<FieldId, size_t>, std::unique_ptr<FieldInput>> inputs_;
    mutable std::vector<std::unique_ptr<FieldInput>> retiring_;
};

} // namespace Data::Cpu
