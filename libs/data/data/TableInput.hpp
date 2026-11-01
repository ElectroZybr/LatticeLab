#pragma once

#include <memory>
#include <optional>
#include <vector>

#include <transfer/Input.hpp>

#include "Table.hpp"

namespace Data {

/// Последняя версия выбранных колонок таблицы в памяти читателя; за раскладкой следит сам.
/// Перед уничтожением — close() и обслуживание домена до idle().
class TableInput {
    struct Placement {
        Transfer::Layout layout;
        std::vector<uint64_t> offsets; // выбранных колонок, по порядку
        size_t capacity;
    };

public:
    /// Доставленная версия в любом домене, в том числе на GPU; живёт, пока жива Version.
    class Version {
    public:
        const std::shared_ptr<const Transfer::ReadLease>& lease() const noexcept { return lease_; }
        /// Смещение `position`-й выбранной колонки в байтах — для шейдера.
        uint64_t offset(size_t position) const { return placement_->offsets.at(position); }
        /// Ёмкость в строках; сами строки — в заголовке.
        size_t capacity() const noexcept { return placement_->capacity; }

    private:
        Version(std::shared_ptr<const Transfer::ReadLease> lease, std::shared_ptr<const Placement> placement)
            : lease_(std::move(lease)), placement_(std::move(placement)) {}
        std::shared_ptr<const Transfer::ReadLease> lease_;
        std::shared_ptr<const Placement> placement_;
        friend class TableInput;
    };

    TableInput(Transfer::SourceAPI& source, Table::Columns columns, Transfer::DomainAPI& domain,
               Transfer::LinkOptions options = {})
        : columns_(std::move(columns)), input_(source, domain, project(std::move(options), columns_)) {}

    /// Пусто до первой доставки и после close().
    std::optional<Version> latest() const {
        auto lease = input_.latest();
        if (!lease) return std::nullopt;
        const auto& layout = lease->storage().layout();
        if (!placement_ || placement_->layout != layout) {
            std::vector<uint64_t> offsets(columns_.indices().size());
            for (size_t i = 0; i < offsets.size(); ++i) offsets[i] = columns_.offset(i, layout);
            placement_ = std::make_shared<const Placement>(layout, std::move(offsets), columns_.capacity(layout));
        }
        return Version{std::move(lease), placement_};
    }

    /// Последняя версия в host-памяти: колонки по Column<Tag>.
    std::optional<Table::Read> tryRead() const {
        if (auto lease = input_.tryRead()) return columns_.read(std::move(*lease));
        return std::nullopt;
    }

    const Table::Columns& columns() const noexcept { return columns_; }
    Transfer::TransferStats stats() const { return input_.stats(); }
    std::exception_ptr error() const { return input_.error(); }
    void close() { input_.close(); }
    bool idle() const { return input_.idle(); }

private:
    static Transfer::LinkOptions project(Transfer::LinkOptions options, const Table::Columns& columns) {
        options.projection = columns.transfer();
        return options;
    }
    Table::Columns columns_;
    Transfer::Input input_;
    mutable std::shared_ptr<const Placement> placement_;
};

}
