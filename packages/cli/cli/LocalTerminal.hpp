#pragma once

#include "KeyBindings.hpp"
#include "VtTerminal.hpp"

namespace Console {

class LocalTerminal final : public VtTerminal {
public:
    explicit LocalTerminal(const KeyBindings& keys);
    ~LocalTerminal() override;
};

}
