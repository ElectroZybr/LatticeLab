#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TableAPI.hpp>
#include <transfer/Domain.hpp>
#include <transfercpu/Storage.hpp>

#include "Color.hpp"
#include "Table.hpp"

namespace Data {

/// Адаптер любой `Data::Table` к контракту `Lattice::Table`: склеивает части по порядку,
/// читает окна и ячейки через `Transfer::Versions::read` в домен `host` (без копии для CPU,
/// через транспорт для GPU/удалённой памяти) и публикует новые версии при правке. Аренды
/// не удерживаются дольше одного вызова, чтобы не занимать буферы владельца.
class TableAdapter final : public Lattice::Table {
    using Error = Lattice::Exception<TableAdapter>;

public:
    using PostFn = std::function<void(std::function<void()>)>;

    explicit TableAdapter(Data::Table& table, Transfer::DomainAPI& host, std::function<void()> onWritten = {},
                          std::function<void()> serve = {}, PostFn post = {})
        : table_(table), host_(host), onWritten_(std::move(onWritten)), serve_(std::move(serve)),
          post_(std::move(post)), async_(std::make_shared<AsyncState>()) {}

    ~TableAdapter() override {
        if (async_) {
            std::scoped_lock lock(async_->mutex);
            async_->alive = false;
        }
    }

    bool canAddRow() const noexcept override { return true; }

    size_t rows() const noexcept override {
        size_t total = 0;
        for (size_t part = 0; part < table_.count(); ++part) total += table_.rows(part);
        return total;
    }

    size_t columns() const noexcept override {
        size_t total = 0;
        for (const auto field : table_.fields()) total += table_.schema(field).columns.size();
        return total;
    }

    Lattice::ColumnView column(size_t index) const override {
        const auto [field, localCol] = locateColumn(index);
        const auto& col = table_.schema(field).columns[localCol];
        return {col.name, col.type, nullptr, rows(), col.type.size};
    }

    bool columnReadable(size_t index) const override {
        const auto [field, localCol] = locateColumn(index);
        return table_.schema(field).columns[localCol].type.read != nullptr;
    }

    bool columnEditable(size_t index) const override {
        const auto [field, localCol] = locateColumn(index);
        return table_.schema(field).columns[localCol].type.write != nullptr;
    }

    Lattice::Value cell(size_t column, size_t row) const override {
        const auto [field, localCol] = locateColumn(column);
        const auto& type = table_.schema(field).columns[localCol].type;
        if (!type.read)
            throw Lattice::Exception<Lattice::Table>("Column '{}' of '{}' has no value form",
                                                     table_.schema(field).columns[localCol].name, type.name);
        const auto [part, localRow] = locateRow(row);
        auto& versions = const_cast<Data::Table&>(table_).field(field, part);
        const auto latest = versions.source().latest();
        if (!latest) return Lattice::Value{};
        const auto lease = deliver(versions, *latest);
        const auto schema = findSchema(field, lease);
        const auto view = Cpu::columns(lease, *schema);
        if (localRow >= view.rows()) return Lattice::Value{};
        return type.read(view.element(localCol, localRow));
    }

    Lattice::Array readRows(Lattice::TableWindow win) const override {
        const size_t total = rows();
        const size_t begin = std::min(total, win.firstRow);
        const size_t end = begin + std::min(total - begin, win.rowCount);
        const size_t totalCols = columns();
        const size_t beginCol = std::min(totalCols, win.firstCol);
        const size_t colCount = std::min(totalCols - beginCol, win.colCount);
        const size_t endCol = beginCol + colCount;
        Lattice::Array result;
        result.resize(end - begin);
        for (auto& entry : result) entry = Lattice::Value{Lattice::Array(colCount)};
        if (begin == end || colCount == 0) return result;

        size_t partOffset = 0;
        for (size_t part = 0; part < table_.count() && partOffset < end; ++part) {
            const size_t partRows = table_.rows(part);
            const size_t partEnd = partOffset + partRows;
            if (partEnd > begin) {
                const size_t from = std::max(begin, partOffset) - partOffset;
                const size_t to = std::min(end, partEnd) - partOffset;
                fillPartRows(part, partOffset, from, to, begin, beginCol, endCol, result);
            }
            partOffset = partEnd;
        }
        return result;
    }

    bool readBinaryWindow(Lattice::TableWindow win, std::vector<std::byte>& out, uint64_t& stamp) const override {
        if (!post_) return readBinaryWindowLocal(win, out, stamp);
        bool schedule = false;
        uint64_t scheduleStamp = stamp;
        {
            std::scoped_lock lock(async_->mutex);
            if (!async_->supported) {
                out.clear();
                return false;
            }
            if (async_->ready && async_->readyWin.firstRow == win.firstRow &&
                async_->readyWin.rowCount == win.rowCount && async_->readyWin.firstCol == win.firstCol &&
                async_->readyWin.colCount == win.colCount) {
                out = std::move(async_->readyBuffer);
                stamp = async_->readyStamp;
                async_->ready = false;
            } else {
                out.clear();
                if (async_->ready) async_->ready = false;
            }
            if (!async_->inFlight) {
                async_->inFlight = true;
                schedule = true;
                scheduleStamp = stamp;
            }
        }
        if (schedule) {
            post_([self = this, state = async_, win, prevStamp = scheduleStamp]() {
                {
                    std::scoped_lock lock(state->mutex);
                    if (!state->alive) {
                        state->inFlight = false;
                        return;
                    }
                }
                std::vector<std::byte> local;
                uint64_t nextStamp = prevStamp;
                const bool ok = self->readBinaryWindowLocal(win, local, nextStamp);
                std::scoped_lock lock(state->mutex);
                state->inFlight = false;
                if (!state->alive) return;
                if (!ok) {
                    state->supported = false;
                    return;
                }
                if (!local.empty()) {
                    state->ready = true;
                    state->readyWin = win;
                    state->readyStamp = nextStamp;
                    state->readyBuffer = std::move(local);
                }
            });
        }
        return true;
    }

    bool readBinaryWindowLocal(Lattice::TableWindow win, std::vector<std::byte>& out, uint64_t& stamp) const {
        const auto fields = table_.fields();
        const size_t totalCols = columns();
        const size_t beginCol = std::min(totalCols, win.firstCol);
        const size_t colCount = std::min(totalCols - beginCol, win.colCount);
        const size_t endCol = beginCol + colCount;

        std::vector<Lattice::BinaryColumnType> colTypes;
        colTypes.reserve(colCount);
        size_t scanCol = 0;
        for (const auto field : fields) {
            for (const auto& col : table_.schema(field).columns) {
                if (scanCol >= beginCol && scanCol < endCol) {
                    if (!col.type.read) {
                        colTypes.push_back(Lattice::BinaryColumnType::Null);
                    } else if (col.type.binaryType == Lattice::BinaryColumnType::Null) {
                        out.clear();
                        return false;
                    } else {
                        colTypes.push_back(col.type.binaryType);
                    }
                }
                ++scanCol;
            }
        }

        const size_t total = rows();
        const size_t begin = std::min(total, win.firstRow);
        const size_t end = begin + std::min(total - begin, win.rowCount);
        const size_t rowCount = end - begin;

        struct PartWindow {
            size_t part = 0;
            size_t from = 0;
            size_t to = 0;
            size_t outOffset = 0;
        };
        std::vector<PartWindow> windows;
        size_t partOffset = 0;
        for (size_t part = 0; part < table_.count() && partOffset < end; ++part) {
            const size_t partRows = table_.rows(part);
            const size_t partEnd = partOffset + partRows;
            if (partEnd > begin) {
                const size_t from = std::max(begin, partOffset) - partOffset;
                const size_t to = std::min(end, partEnd) - partOffset;
                windows.push_back(PartWindow{part, from, to, partOffset + from - begin});
            }
            partOffset = partEnd;
        }

        const Transfer::DomainId hostDomain = host_.provider().domain();
        std::vector<std::optional<Transfer::Snapshot>> snapshots(fields.size() * windows.size());
        uint64_t nextStamp = 14695981039346656037ULL;
        const auto mix = [&nextStamp](uint64_t v) {
            nextStamp ^= v;
            nextStamp *= 1099511628211ULL;
        };
        mix(total);
        mix(begin);
        mix(rowCount);
        mix(totalCols);
        mix(beginCol);
        mix(colCount);

        size_t fieldColOffset = 0;
        for (size_t fi = 0; fi < fields.size(); ++fi) {
            const auto field = fields[fi];
            const auto& declared = table_.schema(field).columns;
            const size_t fieldCols = declared.size();
            const size_t fieldEnd = fieldColOffset + fieldCols;
            bool anyReadable = false;
            if (fieldEnd > beginCol && fieldColOffset < endCol) {
                const size_t cFrom = std::max(beginCol, fieldColOffset) - fieldColOffset;
                const size_t cTo = std::min(endCol, fieldEnd) - fieldColOffset;
                for (size_t c = cFrom; c < cTo; ++c)
                    if (declared[c].type.read != nullptr) {
                        anyReadable = true;
                        break;
                    }
            }
            fieldColOffset = fieldEnd;
            if (!anyReadable) continue;
            for (size_t wi = 0; wi < windows.size(); ++wi) {
                auto& versions = const_cast<Data::Table&>(table_).field(field, windows[wi].part);
                const auto latest = versions.source().latest();
                if (!latest) {
                    mix(0);
                    continue;
                }
                if (latest->domain() != hostDomain) {
                    out.clear();
                    return false;
                }
                if (latest->produced().status() != Transfer::Completion::Status::Ready) {
                    out.clear();
                    return true;
                }
                const auto snapStamp = latest->stamp();
                mix(snapStamp.dataset.high);
                mix(snapStamp.dataset.low);
                mix(snapStamp.version.epoch);
                mix(snapStamp.version.revision);
                snapshots[fi * windows.size() + wi] = *latest;
            }
        }
        if (nextStamp == 0) nextStamp = 1;
        if (stamp != 0 && stamp == nextStamp) {
            out.clear();
            return true;
        }
        stamp = nextStamp;

        Lattice::BinaryTableWriter writer(out);
        writer.begin(total, begin, rowCount, totalCols, beginCol, colTypes);

        size_t colIndex = 0;
        for (size_t fi = 0; fi < fields.size(); ++fi) {
            const auto field = fields[fi];
            const auto& declared = table_.schema(field);
            const size_t fieldCols = declared.columns.size();
            const size_t fieldEnd = colIndex + fieldCols;
            if (fieldEnd <= beginCol || colIndex >= endCol) {
                colIndex = fieldEnd;
                continue;
            }
            const size_t cFrom = std::max(beginCol, colIndex) - colIndex;
            const size_t cTo = std::min(endCol, fieldEnd) - colIndex;

            struct OpenedWindow {
                PartWindow win;
                std::optional<ColumnsView<const std::byte>> view;
                std::optional<Transfer::ReadLease> lease;
            };
            std::vector<OpenedWindow> opened;
            bool needField = false;
            if (rowCount > 0) {
                for (size_t c = cFrom; c < cTo; ++c)
                    if (declared.columns[c].type.read != nullptr) {
                        needField = true;
                        break;
                    }
            }
            if (needField) {
                opened.reserve(windows.size());
                for (size_t wi = 0; wi < windows.size(); ++wi) {
                    auto& item = opened.emplace_back(OpenedWindow{windows[wi], std::nullopt, std::nullopt});
                    if (const auto& snap = snapshots[fi * windows.size() + wi]) {
                        item.lease.emplace(snap->read());
                        const auto schema = findSchema(field, *item.lease);
                        item.view.emplace(Cpu::columns(*item.lease, *schema));
                    }
                }
            }

            for (size_t c = cFrom; c < cTo; ++c) {
                const auto kind = colTypes[colIndex + c - beginCol];
                if (kind == Lattice::BinaryColumnType::Null) continue;
                if (kind == Lattice::BinaryColumnType::Utf8) {
                    const size_t colStart = out.size();
                    const size_t offsetsBytes = (rowCount + 1) * sizeof(uint32_t);
                    out.resize(colStart + offsetsBytes, std::byte{0});
                    uint32_t byteCursor = 0;
                    for (const auto& item : opened) {
                        if (!item.view) continue;
                        const size_t availEnd = std::min(item.win.to, item.view->rows());
                        for (size_t r = item.win.from; r < availEnd; ++r) {
                            const auto& text = *static_cast<const std::string*>(item.view->element(c, r));
                            const size_t outRow = item.win.outOffset + (r - item.win.from);
                            const uint32_t startOff = byteCursor;
                            std::memcpy(out.data() + colStart + outRow * sizeof(uint32_t), &startOff, sizeof(uint32_t));
                            const size_t dst = out.size();
                            out.resize(dst + text.size());
                            if (!text.empty()) std::memcpy(out.data() + dst, text.data(), text.size());
                            byteCursor += static_cast<uint32_t>(text.size());
                            const uint32_t endOff = byteCursor;
                            std::memcpy(out.data() + colStart + (outRow + 1) * sizeof(uint32_t), &endOff,
                                        sizeof(uint32_t));
                        }
                    }
                    // Заполнить неактивные хвосты концом последней строки, если буфер части короче окна.
                    for (size_t r = 0; r <= rowCount; ++r) {
                        uint32_t off = 0;
                        std::memcpy(&off, out.data() + colStart + r * sizeof(uint32_t), sizeof(uint32_t));
                        if (r > 0 && off == 0) {
                            uint32_t prev = 0;
                            std::memcpy(&prev, out.data() + colStart + (r - 1) * sizeof(uint32_t), sizeof(uint32_t));
                            if (prev != 0)
                                std::memcpy(out.data() + colStart + r * sizeof(uint32_t), &prev, sizeof(uint32_t));
                        }
                    }
                    const size_t rem = out.size() & 7;
                    if (rem != 0) out.resize(out.size() + (8 - rem), std::byte{0});
                    continue;
                }

                const size_t elemSize = declared.columns[c].type.size;
                const size_t rawBytes = rowCount * elemSize;
                const size_t alignedBytes = (rawBytes + 7) & ~size_t{7};
                const size_t colStart = out.size();
                out.resize(colStart + alignedBytes, std::byte{0});
                for (const auto& item : opened) {
                    if (!item.view) continue;
                    const size_t availEnd = std::min(item.win.to, item.view->rows());
                    if (availEnd <= item.win.from) continue;
                    const size_t copyCount = availEnd - item.win.from;
                    std::memcpy(out.data() + colStart + item.win.outOffset * elemSize,
                                item.view->element(c, item.win.from), copyCount * elemSize);
                }
            }
            colIndex = fieldEnd;
        }
        return true;
    }

    void resize(size_t newRows) override {
        const size_t current = rows();
        if (newRows == current) return;
        if (table_.count() == 0) throw Error("table has no parts");
        if (newRows < current) {
            size_t drop = current - newRows;
            for (size_t part = table_.count(); part-- > 0 && drop > 0;) {
                const size_t cur = table_.rows(part);
                const size_t take = std::min(cur, drop);
                if (take > 0) {
                    resizePart(part, cur, cur - take);
                    drop -= take;
                }
            }
        } else {
            const size_t last = table_.count() - 1;
            const size_t cur = table_.rows(last);
            const size_t next = cur + (newRows - current);
            if (next > table_.capacity()) table_.reserve(std::max(next, 2 * table_.capacity()), host_);
            resizePart(last, cur, next);
        }
        if (onWritten_) onWritten_();
    }

protected:
    void writeElement(size_t index, size_t row, const void* value) override {
        const auto [field, localCol] = locateColumn(index);
        const auto [part, localRow] = locateRow(row);
        const auto& schema = table_.schema(field);
        const auto& type = schema.columns[localCol].type;
        auto& versions = table_.field(field, part);
        auto write = versions.write(host_);
        if (!write) throw Error("no free buffer for field '{}'", table_.name(field));
        const size_t partRows = table_.rows(part);
        const auto dst = Cpu::columns(*write, schema);
        if (const auto latest = versions.source().latest()) {
            copyIntoWrite(field, versions, *latest, *write, dst, schema, partRows);
        } else {
            std::memset(Transfer::Cpu::map(*write).data(), 0, Transfer::Cpu::map(*write).size());
            dst.setRows(partRows);
        }
        if (type.assign)
            type.assign(dst.element(localCol, localRow), value);
        else
            std::memcpy(dst.element(localCol, localRow), value, type.size);
        versions.publish(std::move(*write));
        written(index, row);
    }

    void written(size_t /*column*/, size_t /*row*/) override {
        if (onWritten_) onWritten_();
    }

private:
    std::pair<Data::Table::FieldId, size_t> locateColumn(size_t index) const {
        size_t offset = index;
        for (const auto field : table_.fields()) {
            const size_t count = table_.schema(field).columns.size();
            if (offset < count) return {field, offset};
            offset -= count;
        }
        throw Lattice::Exception<Lattice::Table>("Column {} out of range", index);
    }

    std::pair<size_t, size_t> locateRow(size_t row) const {
        size_t offset = row;
        for (size_t part = 0; part < table_.count(); ++part) {
            const size_t count = table_.rows(part);
            if (offset < count) return {part, offset};
            offset -= count;
        }
        throw Lattice::Exception<Lattice::Table>("Row {} is out of range [0, {})", row, rows());
    }

    std::shared_ptr<const FieldSchema> findSchema(Data::Table::FieldId field, const Transfer::ReadLease& lease) const {
        auto schema = table_.schemas(field)->find(lease.storage().layout().schema);
        if (!schema) throw Error("unknown schema for field '{}'", table_.name(field));
        return schema;
    }

    Transfer::ReadLease deliver(Transfer::Versions& versions, const Transfer::Snapshot& snapshot) const {
        const auto delivery = versions.read(snapshot, host_);
        while (delivery.completion().status() == Transfer::Completion::Status::Pending) {
            host_.serve();
            if (serve_) serve_();
            if (delivery.completion().status() == Transfer::Completion::Status::Pending) std::this_thread::yield();
        }
        delivery.completion().requireReady();
        return delivery.read();
    }

    void fillPartRows(size_t part, size_t partOffset, size_t from, size_t to, size_t windowStart, size_t beginCol,
                      size_t endCol, Lattice::Array& result) const {
        size_t colOffset = 0;
        for (const auto field : table_.fields()) {
            const auto& declared = table_.schema(field);
            const size_t fieldCols = declared.columns.size();
            const size_t fieldEnd = colOffset + fieldCols;
            if (fieldEnd > beginCol && colOffset < endCol) {
                const size_t cFrom = std::max(beginCol, colOffset) - colOffset;
                const size_t cTo = std::min(endCol, fieldEnd) - colOffset;
                bool anyReadable = false;
                for (size_t c = cFrom; c < cTo; ++c)
                    if (declared.columns[c].type.read != nullptr) {
                        anyReadable = true;
                        break;
                    }
                if (anyReadable) {
                    auto& versions = const_cast<Data::Table&>(table_).field(field, part);
                    if (const auto latest = versions.source().latest()) {
                        const auto lease = deliver(versions, *latest);
                        const auto schema = findSchema(field, lease);
                        const auto view = Cpu::columns(lease, *schema);
                        const size_t rowEnd = std::min(to, view.rows());
                        for (size_t c = cFrom; c < cTo; ++c) {
                            const auto readFn = declared.columns[c].type.read;
                            if (!readFn) continue;
                            for (size_t r = from; r < rowEnd; ++r)
                                std::get<Lattice::ArrayPtr>(result[partOffset + r - windowStart])
                                    ->at(colOffset + c - beginCol) = readFn(view.element(c, r));
                        }
                    }
                }
            }
            colOffset = fieldEnd;
        }
    }

    void copyIntoWrite(Data::Table::FieldId field, Transfer::Versions& versions, const Transfer::Snapshot& latest,
                       Transfer::WriteLease& write, const ColumnsView<std::byte>& dst, const FieldSchema& schema,
                       size_t targetRows) const {
        for (const auto& col : schema.columns) {
            if (col.type.is<std::string>())
                throw Error("TableAdapter does not support raw copy for non-trivial column '{}'", col.name);
        }
        const auto lease = deliver(versions, latest);
        const auto srcSchema = findSchema(field, lease);
        if (srcSchema->key() == schema.key()) {
            const auto from = Transfer::Cpu::map(lease);
            const auto to = Transfer::Cpu::map(write);
            std::memcpy(to.data(), from.data(), std::min(from.size(), to.size()));
            if (dst.rows() < targetRows) dst.setRows(targetRows);
            return;
        }
        const auto src = Cpu::columns(lease, *srcSchema);
        const size_t copyRows = std::min(targetRows, src.rows());
        std::memset(Transfer::Cpu::map(write).data(), 0, Transfer::Cpu::map(write).size());
        for (size_t c = 0; c < schema.columns.size(); ++c) {
            const size_t size = schema.columns[c].type.size;
            std::memcpy(dst.element(c, 0), src.element(c, 0), copyRows * size);
        }
        dst.setRows(targetRows);
    }

    void resizePart(size_t part, size_t prevRows, size_t nextRows) {
        for (const auto field : table_.fields()) {
            auto& versions = table_.field(field, part);
            const auto latest = versions.source().latest();
            if (!latest) continue;
            auto write = versions.write(host_);
            if (!write) throw Error("no free buffer for field '{}'", table_.name(field));
            const auto& schema = table_.schema(field);
            const auto dst = Cpu::columns(*write, schema);
            copyIntoWrite(field, versions, *latest, *write, dst, schema, nextRows);
            if (nextRows > prevRows) {
                for (size_t c = 0; c < schema.columns.size(); ++c) {
                    const size_t size = schema.columns[c].type.size;
                    std::memset(dst.element(c, prevRows), 0, (nextRows - prevRows) * size);
                }
            }
            dst.setRows(nextRows);
            versions.publish(std::move(*write));
        }
        table_.setRows(part, nextRows);
    }

    struct AsyncState {
        std::mutex mutex;
        bool alive = true;
        bool inFlight = false;
        bool ready = false;
        bool supported = true;
        Lattice::TableWindow readyWin{};
        uint64_t readyStamp = 0;
        std::vector<std::byte> readyBuffer;
    };

    Data::Table& table_;
    Transfer::DomainAPI& host_;
    std::function<void()> onWritten_;
    std::function<void()> serve_;
    PostFn post_;
    std::shared_ptr<AsyncState> async_;
};

} // namespace Data
