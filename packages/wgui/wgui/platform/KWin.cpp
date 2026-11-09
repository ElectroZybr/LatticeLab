#include "Placement.hpp"

#include <cstdlib>
#include <dbus/dbus.h>
#include <format>
#include <fstream>
#include <sstream>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace Wgui::Platform {
namespace {
namespace fs = std::filesystem;
using Message = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;

constexpr auto Interface = "org.latticelab.Wgui";
constexpr auto KWinService = "org.kde.KWin";
constexpr auto ScriptingPath = "/Scripting";
constexpr auto ScriptingInterface = "org.kde.kwin.Scripting";
constexpr int CallTimeoutMs = 1000;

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
    dbus_error_free(&error);
    return reply;
}

// KWin passes a JavaScript number as whichever type fits it.
double readNumber(DBusMessageIter& arguments) {
    double value = 0;
    if (dbus_message_iter_get_arg_type(&arguments) == DBUS_TYPE_DOUBLE) {
        dbus_message_iter_get_basic(&arguments, &value);
    } else if (dbus_message_iter_get_arg_type(&arguments) == DBUS_TYPE_INT32) {
        dbus_int32_t integer = 0;
        dbus_message_iter_get_basic(&arguments, &integer);
        value = integer;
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
        if (!loaded || !dbus_message_get_args(loaded.get(), nullptr, DBUS_TYPE_INT32, &id, DBUS_TYPE_INVALID) || id < 0)
            return false;
        const std::string path = std::format("/Scripting/Script{}", id);
        return call(connection_, methodCall(path.c_str(), "org.kde.kwin.Script", "run")) != nullptr;
    }

    void poll() override {
        dbus_connection_read_write(connection_, 0);
        while (DBusMessage* raw = dbus_connection_pop_message(connection_)) handle(Message(raw, dbus_message_unref));
    }

private:
    DBusConnection* connection_;
    fs::path script_;
    std::string plugin_;
    PlacementCallbacks callbacks_;

    void handle(const Message& message) {
        const bool position = dbus_message_is_method_call(message.get(), Interface, "position");
        if (!position && !dbus_message_is_method_call(message.get(), Interface, "moved")) return;

        DBusMessageIter arguments;
        dbus_message_iter_init(message.get(), &arguments);
        const std::string name = readString(arguments);
        Message reply(dbus_message_new_method_return(message.get()), dbus_message_unref);
        if (position) {
            const auto saved = callbacks_.saved(name);
            const dbus_bool_t found = saved.has_value();
            const auto box = saved.value_or(WindowBox{});
            dbus_message_append_args(reply.get(), DBUS_TYPE_BOOLEAN, &found, DBUS_TYPE_DOUBLE, &box.x, DBUS_TYPE_DOUBLE,
                                     &box.y, DBUS_TYPE_DOUBLE, &box.width, DBUS_TYPE_DOUBLE, &box.height,
                                     DBUS_TYPE_INVALID);
        } else {
            const double x = readNumber(arguments);
            const double y = readNumber(arguments);
            callbacks_.moved(name, x, y);
        }
        dbus_connection_send(connection_, reply.get(), nullptr);
    }
};
}

// Without the session, KWin or its scripting the windows simply open where the compositor puts them.
std::unique_ptr<Placement> startPlacement(const fs::path& script, int pid, PlacementCallbacks callbacks) {
    const char* runtimeDirectory = std::getenv("XDG_RUNTIME_DIR");
    std::ifstream source(script);
    if (!kdeWayland() || !runtimeDirectory || !source) return nullptr;

    DBusConnection* connection = dbus_bus_get_private(DBUS_BUS_SESSION, nullptr);
    if (!connection) return nullptr;
    dbus_connection_set_exit_on_disconnect(connection, false);

    std::stringstream text;
    text << source.rdbuf();
    const auto filled =
        replaced(replaced(text.str(), "@SERVICE@", dbus_bus_get_unique_name(connection)), "@PID@", std::to_string(pid));
    const auto stem = std::format("lattice-wgui-placement-{}", pid);
    auto file = fs::path(runtimeDirectory) / (stem + ".js");
    std::ofstream(file) << filled;

    auto placement = std::make_unique<KWin>(connection, std::move(file), stem, std::move(callbacks));
    return placement->start() ? std::move(placement) : nullptr;
}

}
