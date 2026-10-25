#pragma once

#include <string>
#include <string_view>

#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/TreeView.hpp>

#include "Terminal.hpp"

namespace Console {

/// Rules of a param as the CLI shows them after its value: ` [1e-06 … 0.1]`, ` ∈ {a, b}`.
std::string formatRules(const Lattice::ParamRules& rules);

class CommandDispatcher {
    ExportsView exports_;
    Lattice::TreeView tree_;
    const Lattice::TextTheme* theme_ = &Lattice::TextTheme::system();
    void reply(Terminal&, Level, std::string_view) const;
    void reply(Terminal&, std::string_view) const;
    void refused(Terminal&, std::string_view name, std::string_view input,
        const Lattice::ParamRejection&, const Lattice::ParamRules&) const;
    
public:
    void setTheme(const Lattice::TextTheme& theme) { theme_ = &theme; }
    void setExports(ExportsView exports) { exports_ = exports; }
    void setTree(Lattice::TreeView tree) { tree_ = tree; }
    void execute(Terminal& terminal, std::string_view command) const;
    ExportsView getExports() { return exports_; }
};

}
