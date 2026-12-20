#pragma once

#include <optional>
#include <async/Job.hpp>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <lattice-logger/LogMode.hpp>
#include <lattice-tools/TextFormatter.hpp>

#include "Terminal.hpp"

namespace Console {

std::string formatRules(const Lattice::ParamRules& rules);

class CommandDispatcher {
    Lattice::ExportsView exports_;
    Lattice::TreeView tree_;
    const Lattice::TextTheme* theme_ = &Lattice::TextTheme::system();
    void reply(Terminal&, Level, std::string_view) const;
    void reply(Terminal&, std::string_view) const;
    void refused(Terminal&, std::string_view name, std::string_view input, const Lattice::ParamRejection&,
                 const Lattice::ParamRules&) const;

    /// A selector as typed, resolved; `error` explains a bad path or id.
    struct Target {
        Lattice::NodeId node = Lattice::InvalidNodeId;
        Lattice::ResolvedExport resolved;
        std::string_view name;
        std::string error;
    };
    Target resolve(Lattice::NodeId current, std::string_view selector) const;
    /// Child nodes as `<dir><label>/` and, with `exports`, names visible there as `<dir><name>`.
    void completeSelector(Lattice::NodeId current, std::string_view word, bool exports,
                          std::vector<std::string>& result) const;

public:
    void setTheme(const Lattice::TextTheme& theme) { theme_ = &theme; }
    void setExports(Lattice::ExportsView exports) { exports_ = exports; }
    void setTree(Lattice::TreeView tree) { tree_ = tree; }
    struct Executed {
        bool ok = false;
        Lattice::ExportId id = Lattice::InvalidExportId;
        std::optional<Async::Job> job; // the work an action started, for `--watch`
    };
    /// `<export> [value]`, where an export is a name or `#<exportId>`, optionally after a node
    /// path (`folder/run`, `#12/run`): the path becomes the context of the name and the action.
    Executed execute(Terminal& terminal, std::string_view command) const;
    /// Whole lines that `text` (typed up to the cursor) may become: the word being typed
    /// completed from the tree and the exports, as `execute` would read it. Sorted.
    std::vector<std::string> complete(Lattice::NodeId current, std::string_view text) const;
    Lattice::ExportsView getExports() { return exports_; }
};

}
