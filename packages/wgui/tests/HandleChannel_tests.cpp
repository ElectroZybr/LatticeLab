#include <lattice-test/Tests.hpp>
// The local socket of shared frames (Linux): the peer proves itself with the token, a frame carries its own copy of
// the buffer's handle, what the peer gives back reaches poll().
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wgui/HandleChannel.hpp>

namespace {
int connectTo(const std::string& address) {
    const int peer = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    sockaddr_un target{};
    target.sun_family = AF_UNIX;
    std::memcpy(target.sun_path + 1, address.data() + 1, address.size() - 1);
    ::connect(peer, reinterpret_cast<sockaddr*>(&target), socklen_t(offsetof(sockaddr_un, sun_path) + address.size()));
    return peer;
}

void hello(int peer, const std::string& token) {
    std::string message(4, '\0');
    message[0] = 1;
    message += token;
    ::send(peer, message.data(), message.size(), 0);
}
}

TEST(Wgui_handleChannelTrustsTheTokenAndPassesHandles, Lattice::Fixture) {
    Wgui::HandleChannel channel{"secret"};
    REQUIRE((channel.address().starts_with("@")), "an abstract socket address");

    const int stranger = connectTo(channel.address());
    hello(stranger, "wrong");
    channel.poll();
    REQUIRE((!channel.connected()), "a peer with another token is dropped");
    ::close(stranger);

    const int peer = connectTo(channel.address());
    hello(peer, "secret");
    channel.poll();
    REQUIRE((channel.connected()), "the peer with the token of the page is trusted");

    int pipe[2];
    REQUIRE((::pipe(pipe) == 0));
    FrameSourceAPI::Frame frame;
    frame.width = 640;
    frame.height = 480;
    frame.number = 7;
    frame.shared = {.handle = pipe[1], .buffer = 42, .generation = 3, .stride = 2560, .offset = 0, .modifier = 9};
    REQUIRE((channel.send(5, frame)), "the frame is sent");

    uint32_t record[12]{};
    iovec part{record, sizeof(record)};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    msghdr message{};
    message.msg_iov = &part;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    REQUIRE((::recvmsg(peer, &message, 0) == 48), "one record of the frame");
    REQUIRE((record[0] == 2 && record[1] == 5 && record[2] == 42 && record[4] == 640), "stream, buffer and size");
    const cmsghdr* header = CMSG_FIRSTHDR(&message);
    REQUIRE((header && header->cmsg_type == SCM_RIGHTS), "the handle travels with the record");
    int received = -1;
    std::memcpy(&received, CMSG_DATA(header), sizeof(int));
    REQUIRE((::write(received, "x", 1) == 1), "the peer's copy reaches the same buffer");
    char byte = 0;
    REQUIRE((::read(pipe[0], &byte, 1) == 1 && byte == 'x'));

    const uint32_t released[3]{3, 5, 42};
    ::send(peer, released, sizeof(released), 0);
    const auto back = channel.poll();
    REQUIRE((back.size() == 1 && back[0].stream == 5 && back[0].buffer == 42), "the buffer comes back to its stream");
    ::close(received);
    ::close(pipe[0]);
    ::close(pipe[1]);
    ::close(peer);
}
