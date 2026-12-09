#include "Placement.hpp"

#include <chrono>
#include <cstdlib>
#include <dbus/dbus.h>
#include <format>
#include <fstream>
#include <lattice-messages/Messages.hpp>
#include <sstream>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unistd.h>

namespace Wgui::Platform {
namespace {
namespace fs = std::filesystem;
using Message = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;
using Clock = std::chrono::steady_clock;

constexpr auto Interface = "org.latticelab.Wgui";
constexpr auto KWinService = "org.kde.KWin";
constexpr auto ScriptingPath = "/Scripting";
constexpr auto ScriptingInterface = "org.kde.kwin.Scripting";
constexpr int CallTimeoutMs = 1000;
constexpr auto WatchTimeout = std::chrono::seconds(1);

bool kdeWayland() {
    const char* session = std::getenv("XDG_SESSION_TYPE");
    const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
    return session && desktop && std::string_view(session) == "wayland" &&
           std::string_view(desktop).find("KDE") != std::string_view::npos;
}

std::string replaced(std::string text, std::string_view from, std::string_view to) {
    for (auto at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
        text.replace(at, from.size(), to);
    return text;
}

Message methodCall(const char* path, const char* interface, const char* method) {
    return Message(dbus_message_new_method_call(KWinService, path, interface, method), dbus_message_unref);
}

Message call(DBusConnection* connection, const Message& request) {
    DBusError error;
    dbus_error_init(&error);
    Message reply(dbus_connection_send_with_reply_and_block(connection, request.get(), CallTimeoutMs, &error),
                  dbus_message_unref);
    if (!reply && dbus_error_is_set(&error))
        Lattice::Message::warning("Wgui", "KWin D-Bus call failed: {}",
                                  error.message ? error.message : "unknown error");
    dbus_error_free(&error);
    return reply;
}

// KWin passes a JavaScript number as whichever type fits it.
double readNumber(DBusMessageIter& arguments) {
    double value = 0;
    const int type = dbus_message_iter_get_arg_type(&arguments);
    if (type == DBUS_TYPE_DOUBLE) {
        dbus_message_iter_get_basic(&arguments, &value);
    } else if (type == DBUS_TYPE_INT32) {
        dbus_int32_t integer = 0;
        dbus_message_iter_get_basic(&arguments, &integer);
        value = integer;
    } else if (type == DBUS_TYPE_UINT32) {
        dbus_uint32_t integer = 0;
        dbus_message_iter_get_basic(&arguments, &integer);
        value = integer;
    } else if (type == DBUS_TYPE_INT64) {
        dbus_int64_t integer = 0;
        dbus_message_iter_get_basic(&arguments, &integer);
        value = static_cast<double>(integer);
    } else if (type == DBUS_TYPE_UINT64) {
        dbus_uint64_t integer = 0;
        dbus_message_iter_get_basic(&arguments, &integer);
        value = static_cast<double>(integer);
    }
    dbus_message_iter_next(&arguments);
    return value;
}

std::string readString(DBusMessageIter& arguments) {
    if (dbus_message_iter_get_arg_type(&arguments) != DBUS_TYPE_STRING) return {};
    const char* value = nullptr;
    dbus_message_iter_get_basic(&arguments, &value);
    dbus_message_iter_next(&arguments);
    return value;
}

class KWin final : public Placement {
public:
    KWin(DBusConnection* connection, fs::path script, std::string plugin, PlacementCallbacks callbacks)
        : connection_(connection), script_(std::move(script)), plugin_(std::move(plugin)),
          callbacks_(std::move(callbacks)) {}

    ~KWin() override {
        const auto request = methodCall(ScriptingPath, ScriptingInterface, "unloadScript");
        const char* plugin = plugin_.c_str();
        dbus_message_append_args(request.get(), DBUS_TYPE_STRING, &plugin, DBUS_TYPE_INVALID);
        call(connection_, request);
        dbus_connection_close(connection_);
        dbus_connection_unref(connection_);
        std::error_code ignored;
        fs::remove(script_, ignored);
    }

    bool start() {
        const auto load = methodCall(ScriptingPath, ScriptingInterface, "loadScript");
        const std::string file = script_.string();
        const char* filePath = file.c_str();
        const char* plugin = plugin_.c_str();
        dbus_message_append_args(load.get(), DBUS_TYPE_STRING, &filePath, DBUS_TYPE_STRING, &plugin, DBUS_TYPE_INVALID);
        const auto loaded = call(connection_, load);
        dbus_int32_t id = -1;
        if (!loaded || !dbus_message_get_args(loaded.get(), nullptr, DBUS_TYPE_INT32, &id, DBUS_TYPE_INVALID) ||
            id < 0) {
            Lattice::Message::warning("Wgui", "KWin placement: failed to load script '{}'", filePath);
            return false;
        }
        const std::string path = std::format("/Scripting/Script{}", id);
        call(connection_, methodCall(path.c_str(), "org.kde.kwin.Script", "run"));
        poll();
        if (ready_) return true;

        // KWin can reuse an occupied script ID after unloading an earlier script.
        // The named script is loaded, but run() can reach the script already registered at that path.
        if (call(connection_, methodCall(ScriptingPath, ScriptingInterface, "start"))) return true;
        Lattice::Message::warning("Wgui", "KWin placement: failed to start '{}'", plugin_);
        return false;
    }

    void poll() override {
        dbus_connection_read_write(connection_, 0);
        while (DBusMessage* raw = dbus_connection_pop_message(connection_)) handle(Message(raw, dbus_message_unref));
        const auto now = Clock::now();
        for (auto& [name, position] : positions_) {
            if (!position.watch) continue;
            refresh(name, position);
            auto& watch = *position.watch;
            if (watch.after == position.revision && now < watch.until) continue;
            sendPosition(watch.message, position, watch.after != position.revision);
            position.watch.reset();
        }
    }

private:
    DBusConnection* connection_;
    fs::path script_;
    std::string plugin_;
    PlacementCallbacks callbacks_;

    struct Watch {
        Message message;
        dbus_uint32_t after;
        Clock::time_point until;
    };
    struct Position {
        std::optional<WindowBox> box;
        dbus_uint32_t revision = 0;
        std::optional<Watch> watch;
    };
    std::unordered_map<std::string, Position> positions_;
    bool ready_ = false;

    void acknowledge(const Message& request) {
        Message reply(dbus_message_new_method_return(request.get()), dbus_message_unref);
        dbus_connection_send(connection_, reply.get(), nullptr);
        dbus_connection_flush(connection_);
    }

    void refresh(const std::string& name, Position& position) {
        const auto saved = callbacks_.saved(name);
        if (saved.has_value() != position.box.has_value() ||
            (saved && (saved->x != position.box->x || saved->y != position.box->y)))
            ++position.revision;
        position.box = saved;
    }

    void sendPosition(const Message& request, const Position& position, bool changed) {
        Message reply(dbus_message_new_method_return(request.get()), dbus_message_unref);
        const dbus_bool_t found = changed && position.box.has_value();
        const auto box = position.box.value_or(WindowBox{});
        dbus_message_append_args(reply.get(), DBUS_TYPE_BOOLEAN, &found, DBUS_TYPE_DOUBLE, &box.x, DBUS_TYPE_DOUBLE,
                                 &box.y, DBUS_TYPE_DOUBLE, &box.width, DBUS_TYPE_DOUBLE, &box.height, DBUS_TYPE_UINT32,
                                 &position.revision, DBUS_TYPE_INVALID);
        dbus_connection_send(connection_, reply.get(), nullptr);
        dbus_connection_flush(connection_);
    }

    void handle(Message message) {
        if (dbus_message_is_method_call(message.get(), Interface, "ready")) {
            ready_ = true;
            acknowledge(message);
            return;
        }
        const bool initial = dbus_message_is_method_call(message.get(), Interface, "position");
        const bool watch = dbus_message_is_method_call(message.get(), Interface, "watchPosition");
        if (!initial && !watch && !dbus_message_is_method_call(message.get(), Interface, "moved")) return;

        DBusMessageIter arguments;
        dbus_message_iter_init(message.get(), &arguments);
        const std::string name = readString(arguments);
        auto& position = positions_[name];
        refresh(name, position);
        if (initial) {
            sendPosition(message, position, true);
            return;
        }
        if (watch) {
            const auto after = readNumber(arguments);
            if (after != position.revision)
                sendPosition(message, position, true);
            else
                position.watch = Watch{std::move(message), position.revision, Clock::now() + WatchTimeout};
            return;
        }
        const double x = readNumber(arguments);
        const double y = readNumber(arguments);
        if (readNumber(arguments) == position.revision) {
            callbacks_.moved(name, x, y);
            position.box = callbacks_.saved(name);
        }
        acknowledge(message);
    }
};
}

// Without the session, KWin or its scripting the windows simply open where the compositor puts them.
std::unique_ptr<Placement> startPlacement(const fs::path& script, int pid, PlacementCallbacks callbacks) {
    if (!kdeWayland()) return nullptr;
    const char* runtimeDirectory = std::getenv("XDG_RUNTIME_DIR");
    std::ifstream source(script);
    if (!runtimeDirectory || !source) {
        Lattice::Message::warning("Wgui", "KWin placement skipped (XDG_RUNTIME_DIR or '{}' missing)", script.string());
        return nullptr;
    }

    DBusError error;
    dbus_error_init(&error);
    DBusConnection* connection = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
    if (!connection) {
        Lattice::Message::warning("Wgui", "KWin placement: session D-Bus unavailable: {}",
                                  error.message ? error.message : "unknown error");
        dbus_error_free(&error);
        return nullptr;
    }
    dbus_error_free(&error);
    dbus_connection_set_exit_on_disconnect(connection, false);

    const char* uniqueName = dbus_bus_get_unique_name(connection);
    if (!uniqueName) {
        Lattice::Message::warning("Wgui", "KWin placement: D-Bus connection has no unique name");
        dbus_connection_close(connection);
        dbus_connection_unref(connection);
        return nullptr;
    }

    std::stringstream text;
    text << source.rdbuf();
    const auto filled = replaced(replaced(text.str(), "@SERVICE@", uniqueName), "@PID@", std::to_string(pid));
    const auto stem = std::format("lattice-wgui-placement-{}", pid);
    auto file = fs::path(runtimeDirectory) / (stem + ".js");
    std::ofstream(file) << filled;

    auto placement = std::make_unique<KWin>(connection, std::move(file), stem, std::move(callbacks));
    return placement->start() ? std::move(placement) : nullptr;
}

}
