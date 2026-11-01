#pragma once

#include <transfer/Input.hpp>

#include "Array.hpp"

namespace Data {

/// Последняя версия чужого массива в памяти читателя; перед уничтожением — close() и idle().
template<class T, class Access = Cpu::ArrayAccess<T>>
class ArrayInput {
public:
    using Read = typename Array<T, Access>::Read;

    ArrayInput(::Transfer::Source& source, ::Transfer::DomainAPI& domain, ::Transfer::LinkOptions options = {})
        : input_(source, domain, options) {}
    template<class SourceAccess>
    ArrayInput(Array<T, SourceAccess>& source, ::Transfer::DomainAPI& domain, ::Transfer::LinkOptions options = {})
        : ArrayInput(source.source(), domain, options) {}

    /// Последняя доставленная версия; пусто до первой доставки и после close().
    std::optional<Read> tryRead() const {
        if (auto read = input_.tryRead()) return Read{std::move(*read)};
        return {};
    }

    ::Transfer::TransferStats stats() const { return input_.stats(); }
    std::exception_ptr error() const { return input_.error(); }
    void close() { input_.close(); }
    bool idle() const { return input_.idle(); }

private:
    ::Transfer::Input input_;
};

}
