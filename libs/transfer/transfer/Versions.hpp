#pragma once

#include <memory>
#include <optional>
#include <vector>

#include "BufferPool.hpp"
#include "Domain.hpp"
#include "Link.hpp"
#include "Replica.hpp"
#include "Source.hpp"

namespace Transfer {

/// Версия в домене читателя: без копии, если она там записана, иначе — точный запрос в пути.
class Delivery {
public:
    /// Готова, когда версия в домене читателя и её писатель закончил.
    Completion completion() const;
    /// Только после completion(): до того — ошибка.
    ReadLease read() const;

private:
    explicit Delivery(Snapshot resident) : resident_(std::move(resident)) {}
    explicit Delivery(Request moving) : moving_(std::move(moving)) {}
    std::optional<Snapshot> resident_;
    std::optional<Request> moving_;
    friend class Versions;
};

/// Версии одного Dataset в разных доменах: версия живёт там, где её записали, а читатель другого
/// домена получает именно её — ни новее, ни старше; промежуточные версии никуда не едут.
/// Методы — в контексте владельца транспортов доменов. Перед уничтожением — close() и
/// обслуживание доменов до idle().
class Versions {
public:
    Versions(DatasetId dataset, Layout layout, PoolLimits limits = {.buffers = 2});
    ~Versions();
    Versions(const Versions&) = delete;
    Versions& operator=(const Versions&) = delete;

    /// Буфер следующей версии в домене писателя; пусто, пока все его буферы заняты.
    std::optional<WriteLease> write(DomainAPI& domain);
    /// Новая версия там, где записана; produced — когда писатель закончит.
    Snapshot publish(WriteLease write, Completion produced = {});
    /// Версия `version` в домене читателя; без копии, если она там записана.
    Delivery read(const Snapshot& version, DomainAPI& domain);

    /// Новая раскладка следующих версий (ёмкость, колонки); прежние версии живут в своей.
    void relayout(Layout layout);
    const Layout& layout() const noexcept { return layout_; }

    /// Для читателей последней версии (Input).
    SourceAPI& source() noexcept { return source_; }
    /// Сколько перевезено в другие домены.
    TransferStats stats() const;
    void close();
    bool idle() const;

private:
    struct Writer {
        DomainAPI* domain;
        std::unique_ptr<BufferPool> pool;
    };
    /// Версии из домена `from` в домен `to`: своя копия и Link только точных запросов.
    struct Reader {
        DomainId from, to;
        std::unique_ptr<Replica> replica;
        std::unique_ptr<Link> link;
    };
    Reader& reader(const Snapshot& version, DomainAPI& to);

    Layout layout_;
    PoolLimits limits_;
    Source source_;
    std::vector<Writer> writers_;
    std::vector<Reader> readers_;
};

}
