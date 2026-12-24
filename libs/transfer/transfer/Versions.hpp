#pragma once

#include <memory>
#include <mutex>
#include <optional>
#include <utility>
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
    /// Забирает буфер `version` для записи на месте без копии, если им никто больше не владеет.
    /// При успехе сбрасывает `version` и возвращает WriteLease; иначе не меняет `version` и возвращает пусто.
    std::optional<WriteLease> acquireInPlace(std::optional<Snapshot>& version, DomainAPI& domain);
    /// Новая версия там, где записана; produced — когда писатель закончит.
    Snapshot publish(WriteLease write, Completion produced = {});
    /// Версия `version` в домене читателя; без копии, если она там записана.
    Delivery read(const Snapshot& version, DomainAPI& domain);
    /// Есть ли точный снимок `version` в домене `domain` (владельцем, в Replica или в кэше place()).
    bool resident(const Snapshot& version, DomainAPI& domain) const;
    /// Точный снимок `version` в домене `domain`, если он уже там размещён; иначе пусто.
    std::optional<Snapshot> find(const Snapshot& version, DomainAPI& domain) const;
    /// Закрепляет внешне скопированную версию `sourceVersion` в буфере `dstWrite` для повторных чтений.
    Snapshot place(const Snapshot& sourceVersion, WriteLease dstWrite);

    /// Готовность следующего буфера в домене писателя.
    Completion whenWritable(DomainAPI& domain);
    /// Статистика пула писателя в домене `domain`.
    PoolStats poolStats(DomainAPI& domain) const;
    /// Суммарная статистика пулов (писатели и реплики) по всем доменам.
    PoolStats totalPoolStats() const;
    /// Число доменов с выделенными буферами (писатели и реплики).
    std::size_t activeDomains() const;
    /// Удаляет из кросс-доменного кэша копии версий, устаревших относительно `source().latest()`.
    void trimCache();
    /// Если во всех доменах достаточно свободных буферов сверх `minBuffers`, уменьшает лимит на 1.
    void shrinkIdle(std::size_t minBuffers = 2);
    PoolLimits limits() const noexcept { return limits_; }
    void setLimits(PoolLimits limits);

    /// Новая раскладка следующих версий (ёмкость, колонки); прежние версии живут в своей.
    void relayout(Layout layout);
    const Layout& layout() const noexcept { return layout_; }

    /// Для читателей последней версии (Input).
    SourceAPI& source() noexcept { return source_; }
    const SourceAPI& source() const noexcept { return source_; }
    /// Сколько перевезено в другие домены.
    TransferStats stats() const;
    void close();
    bool idle() const;

private:
    struct Writer {
        DomainAPI* domain;
        std::unique_ptr<BufferPool> pool;
    };
    Writer& writer(DomainAPI& domain);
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
    mutable std::mutex cacheMutex_;
    std::vector<Writer> writers_;
    std::vector<Reader> readers_;
    std::vector<std::pair<DomainId, Snapshot>> cached_;
};

}
