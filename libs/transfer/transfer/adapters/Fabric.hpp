#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

#include <async/Result.hpp>
#include <fabric/Endpoint.hpp>
#include <transfer/Source.hpp>
#include <transfer/Transport.hpp>

/**
 @file Fabric.hpp
 @brief One dataset between two nodes: the same Link, another transport.

 The owner's Publisher tells each new version; the consumer's Receiver turns it into a version
 of a local Source whose storage is only a name of what lies at the owner. A Link follows that
 Source as any other, and its transport asks the owner for the ranges it needs and takes the
 bytes straight into the destination: the consumer pulls, so it is never given more than it
 can take. A version the owner no longer keeps fails the request, the next one goes on.

 CPU memory on both sides; a GPU of the other node is a chain of Links. Both sides use the same
 channel, one per dataset on a connection. Everything runs on the owner thread of the peer, after
 Endpoint::serve. Words of messages are in the byte order of the machines: little-endian ones.
*/

namespace Transfer::Fabric {

class Publisher {
public:
    /// `kept` — the newest versions a request can still get; `source` and `peer` outlive it.
    Publisher(SourceAPI& source, ::Fabric::Peer& peer, std::uint32_t channel, std::size_t kept = 4);
    void serve();
    void close();

private:
    struct Kept {
        std::uint64_t revision;
        Snapshot snapshot;
    };
    struct Reply {
        std::vector<std::uint64_t> words;
        std::optional<ReadLease> lease;
        std::vector<Async::Result<void>> sends;
    };

    void announce();
    void answer(std::span<const std::byte> request);
    void reap();

    SourceAPI& source_;
    ::Fabric::Peer& peer_;
    std::uint32_t channel_;
    std::size_t kept_;
    bool closed_{};
    std::uint64_t revision_{};
    std::deque<Kept> versions_;
    std::optional<Async::Result<std::vector<std::byte>>> request_;
    std::deque<Reply> replies_;
};

class Receiver {
public:
    /// `remote` — the domain standing for the owner's memory; `peer` outlives it.
    Receiver(DatasetId dataset, DomainId remote, ::Fabric::Peer& peer, std::uint32_t channel);
    ~Receiver();

    /// What a Link follows.
    Source& source() noexcept { return source_; }
    TransportAPI& transport() noexcept;
    void serve();
    /// No more versions; the transport closes too, `drain` of it tells when its work is over.
    void close();

private:
    class Pull;

    void told(std::span<const std::byte> message);

    Source source_;
    DomainId remote_;
    ::Fabric::Peer& peer_;
    std::uint32_t channel_;
    bool closed_{};
    std::optional<Async::Result<std::vector<std::byte>>> announce_;
    std::optional<Stamp> last_;
    std::uint64_t lastRevision_{};
    std::unique_ptr<Pull> pull_;
};

}
