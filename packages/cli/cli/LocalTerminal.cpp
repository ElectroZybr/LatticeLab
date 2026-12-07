#include "LocalTerminal.hpp"

#include <iostream>
#include <memory>

#include "platform/Platform.hpp"

namespace Console {
namespace {

class StdioChannel final : public ByteChannel {
public:
    bool enter() override { return raw_.enter(); }
    void leave() override { raw_.leave(); }
    int readByte(int timeoutMs) override { return raw_.readByte(timeoutMs); }
    void write(std::string_view text) override {
        std::cout.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    void flush() override { std::cout.flush(); }

private:
    Platform::RawTerminal raw_;
};

}

LocalTerminal::LocalTerminal(const KeyBindings& keys) : VtTerminal(keys, std::make_unique<StdioChannel>()) {}

LocalTerminal::~LocalTerminal() { detach(); }

}
