#pragma once
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <Lattice/kernel/ExportsView.hpp>

namespace Rgui::Ui {
class ExportWatch {
    struct Sub {
        Lattice::ExportsView ex;
        uint64_t tok = 0;
        bool dirty = false;
        ~Sub() {
            if (tok && ex.exists()) ex.unobserveParameters(tok);
        }
    };
    std::unique_ptr<Sub> sub_;

public:
    void clear() noexcept { sub_.reset(); }
    bool consumeDirty() noexcept { return sub_ && std::exchange(sub_->dirty, false); }
    void watch(Lattice::ExportsView ex, Lattice::ExportId id, Lattice::ExportId sec = Lattice::InvalidExportId) {
        sub_.reset();
        if (!ex.exists() || (id == Lattice::InvalidExportId && sec == Lattice::InvalidExportId)) return;
        sub_ = std::make_unique<Sub>(ex);
        sub_->tok = ex.observeParameters([s = sub_.get(), id, sec](Lattice::ExportId c, Lattice::ParamChange) {
            if (c == id || c == sec) s->dirty = true;
        });
    }
};

inline Lattice::ExportId findExportByPath(Lattice::ExportsView ex, std::string_view path,
                                          Lattice::NodeId anchor = Lattice::InvalidNodeId) {
    if (!ex.exists() || path.empty()) return Lattice::InvalidExportId;
    for (Lattice::ExportId i = 0; anchor == Lattice::InvalidNodeId && i < ex.size(); ++i) anchor = ex.owner(i);
    std::vector<std::string> cand;
    return anchor == Lattice::InvalidNodeId ? Lattice::InvalidExportId : ex.findLinked(anchor, path, cand);
}
} // namespace Rgui::Ui
