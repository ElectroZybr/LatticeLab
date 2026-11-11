// Native module of the Electron main process (Linux): takes the frames that Wgui shares in GPU buffers over its local
// socket (HandleChannel) — a record with its own copy of the buffer's dmabuf handle — and says which buffers the page
// gave back. Node cannot receive handles itself (SCM_RIGHTS).
#include <node_api.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace {
// The records of HandleChannel.cpp.
enum : uint32_t { Hello = 1, FrameRecord = 2, ReleasedRecord = 3 };
struct FrameMessage {
    uint32_t kind, stream, buffer, generation, width, height, stride, offset;
    uint64_t modifier, number;
};
static_assert(sizeof(FrameMessage) == 48);
struct ReleasedMessage { uint32_t kind, stream, buffer; };

struct Received {
    FrameMessage frame;
    int handle;
};

int peer = -1;
std::thread reader;
std::atomic<bool> stopping{false};
napi_threadsafe_function onFrame = nullptr;

napi_value number(napi_env env, double value) {
    napi_value result;
    napi_create_double(env, value, &result);
    return result;
}

void set(napi_env env, napi_value object, const char* name, napi_value value) {
    napi_set_named_property(env, object, name, value);
}

// On the JS thread: one received frame to the callback.
void deliver(napi_env env, napi_value callback, void*, void* data) {
    auto* received = static_cast<Received*>(data);
    if (env) {
        const auto& frame = received->frame;
        napi_value object;
        napi_create_object(env, &object);
        set(env, object, "stream", number(env, frame.stream));
        set(env, object, "buffer", number(env, frame.buffer));
        set(env, object, "generation", number(env, frame.generation));
        set(env, object, "width", number(env, frame.width));
        set(env, object, "height", number(env, frame.height));
        set(env, object, "stride", number(env, frame.stride));
        set(env, object, "offset", number(env, frame.offset));
        set(env, object, "number", number(env, double(frame.number)));
        set(env, object, "handle", number(env, received->handle));
        napi_value modifier;
        const auto text = std::to_string(frame.modifier);
        napi_create_string_utf8(env, text.c_str(), text.size(), &modifier);
        set(env, object, "modifier", modifier);
        napi_value undefined;
        napi_get_undefined(env, &undefined);
        napi_call_function(env, undefined, callback, 1, &object, nullptr);
    } else if (received->handle >= 0) {
        ::close(received->handle);
    }
    delete received;
}

void read() {
    while (!stopping) {
        pollfd waiting{peer, POLLIN, 0};
        if (::poll(&waiting, 1, 200) <= 0) continue;
        FrameMessage frame{};
        iovec part{&frame, sizeof(frame)};
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
        msghdr message{};
        message.msg_iov = &part;
        message.msg_iovlen = 1;
        message.msg_control = control;
        message.msg_controllen = sizeof(control);
        const auto size = ::recvmsg(peer, &message, MSG_CMSG_CLOEXEC);
        if (size <= 0) break; // the runtime is gone
        int handle = -1;
        for (cmsghdr* header = CMSG_FIRSTHDR(&message); header; header = CMSG_NXTHDR(&message, header))
            if (header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS)
                std::memcpy(&handle, CMSG_DATA(header), sizeof(int));
        if (size != sizeof(frame) || frame.kind != FrameRecord) {
            if (handle >= 0) ::close(handle);
            continue;
        }
        napi_call_threadsafe_function(onFrame, new Received{frame, handle}, napi_tsfn_blocking);
    }
}

// connect(address "@name", token, onFrame(frame)) -> true when connected.
napi_value connect(napi_env env, napi_callback_info info) {
    size_t count = 3;
    napi_value args[3];
    napi_get_cb_info(env, info, &count, args, nullptr, nullptr);
    char address[108]{}, token[256]{};
    size_t length = 0, tokenLength = 0;
    napi_get_value_string_utf8(env, args[0], address, sizeof(address), &length);
    napi_get_value_string_utf8(env, args[1], token, sizeof(token), &tokenLength);
    napi_value result;
    napi_get_boolean(env, false, &result);
    if (peer >= 0 || length < 2 || address[0] != '@') return result;

    const int socket = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    sockaddr_un target{};
    target.sun_family = AF_UNIX;
    target.sun_path[0] = '\0'; // the abstract namespace
    std::memcpy(target.sun_path + 1, address + 1, length - 1);
    const auto size = socklen_t(offsetof(sockaddr_un, sun_path) + length);
    if (::connect(socket, reinterpret_cast<sockaddr*>(&target), size) != 0) {
        ::close(socket);
        return result;
    }
    std::string hello(sizeof(uint32_t), '\0');
    const uint32_t kind = Hello;
    std::memcpy(hello.data(), &kind, sizeof(kind));
    hello.append(token, tokenLength);
    if (::send(socket, hello.data(), hello.size(), MSG_NOSIGNAL) != ssize_t(hello.size())) {
        ::close(socket);
        return result;
    }
    peer = socket;
    napi_value name;
    napi_create_string_utf8(env, "wgui-frames", NAPI_AUTO_LENGTH, &name);
    napi_create_threadsafe_function(env, args[2], nullptr, name, 0, 1, nullptr, nullptr, nullptr, deliver, &onFrame);
    reader = std::thread(read);
    napi_get_boolean(env, true, &result);
    return result;
}

// release(stream, buffer): the page no longer shows the buffer.
napi_value release(napi_env env, napi_callback_info info) {
    size_t count = 2;
    napi_value args[2];
    napi_get_cb_info(env, info, &count, args, nullptr, nullptr);
    ReleasedMessage message{ReleasedRecord, 0, 0};
    napi_get_value_uint32(env, args[0], &message.stream);
    napi_get_value_uint32(env, args[1], &message.buffer);
    if (peer >= 0) ::send(peer, &message, sizeof(message), MSG_NOSIGNAL | MSG_DONTWAIT);
    return nullptr;
}

// closeHandle(handle): the import that used it is gone.
napi_value closeHandle(napi_env env, napi_callback_info info) {
    size_t count = 1;
    napi_value arg;
    napi_get_cb_info(env, info, &count, &arg, nullptr, nullptr);
    int32_t handle = -1;
    napi_get_value_int32(env, arg, &handle);
    if (handle >= 0) ::close(handle);
    return nullptr;
}

void cleanup(void*) {
    stopping = true;
    if (reader.joinable()) reader.join();
    if (peer >= 0) ::close(peer);
}
}

NAPI_MODULE_INIT() {
    const std::pair<const char*, napi_callback> functions[] = {
        {"connect", connect}, {"release", release}, {"closeHandle", closeHandle}};
    for (const auto& [name, function] : functions) {
        napi_value value;
        napi_create_function(env, name, NAPI_AUTO_LENGTH, function, nullptr, &value);
        napi_set_named_property(env, exports, name, value);
    }
    napi_add_env_cleanup_hook(env, cleanup, nullptr);
    return exports;
}
