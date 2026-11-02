#pragma once

#include <cstddef>
#include <typeindex>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TypeName.hpp>
#include <transfer/Snapshot.hpp>
#include <transfer/Storage.hpp>

namespace Parallel {

/// Входы и выходы ядра над одной частью: версии полей по тегам; ничем не владеет — аренды
/// держит исполнитель, пока идёт ядро. `Views` даёт вид поля в памяти устройства
/// (`read<Tag>(lease, rows)`, `write<Tag>(lease, rows)`).
template<class Views>
class PartIo {
public:
    PartIo(size_t part, size_t rows) : part_(part), rows_(rows) {}

    size_t part() const noexcept { return part_; }
    size_t rows() const noexcept { return rows_; }

    /// Версия поля своей части, которую стадия читает.
    template<class Tag>
    auto read() const {
        return read<Tag>(part_);
    }
    /// Версия поля другой части — для стадий, которые видят соседей или все строки.
    template<class Tag>
    auto read(size_t part) const {
        for (const auto& in : inputs_)
            if (in.tag == typeid(Tag) && in.part == part) return Views::template read<Tag>(*in.lease, in.rows);
        throw Lattice::Exception<PartIo>("no input '{}' of part {}", Lattice::typeName<Tag>(), part);
    }
    /// Новая версия поля своей части.
    template<class Tag>
    auto write() const {
        for (const auto& out : outputs_)
            if (out.tag == typeid(Tag)) return Views::template write<Tag>(*out.lease, rows_);
        throw Lattice::Exception<PartIo>("no output '{}'", Lattice::typeName<Tag>());
    }

    /// Заполняет исполнитель: по тегу или по его типу, когда тег известен только программе.
    template<class Tag>
    void input(size_t part, const Transfer::ReadLease& lease, size_t rows) {
        input(typeid(Tag), part, lease, rows);
    }
    void input(std::type_index tag, size_t part, const Transfer::ReadLease& lease, size_t rows) {
        inputs_.push_back({tag, part, &lease, rows});
    }
    template<class Tag>
    void output(Transfer::WriteLease& lease) {
        output(typeid(Tag), lease);
    }
    void output(std::type_index tag, Transfer::WriteLease& lease) { outputs_.push_back({tag, &lease}); }

private:
    struct In {
        std::type_index tag;
        size_t part;
        const Transfer::ReadLease* lease;
        size_t rows;
    };
    struct Out {
        std::type_index tag;
        Transfer::WriteLease* lease;
    };
    size_t part_, rows_;
    std::vector<In> inputs_;
    std::vector<Out> outputs_;
};

}
