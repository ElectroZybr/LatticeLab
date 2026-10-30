#pragma once

#include <memory>

#include "KeyBindings.hpp"
#include "Terminal.hpp"

namespace Console {

class LocalTerminal final : public Terminal {
public:
    explicit LocalTerminal(const KeyBindings& keys);
    ~LocalTerminal() override;

protected:
    void onAttach() override;
    void onDetach() override;
    Input onPoll() override;
    void onWrite(std::string_view text) override;
    void onPathChanged(std::string path) override;
    bool onMenu(const Menu& menu) override;
    void onStatus(std::string status) override;
    void onCompletion(Completion completion) override;

private:
    const KeyBindings& keys_;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
