#include "Progress.hpp"

#include <array>
#include <chrono>
#include <format>
#include <sstream>

#include <indicators/progress_bar.hpp>

namespace Console {
namespace {

std::string cells(double share) {
    using namespace indicators;
    std::ostringstream stream;
    ProgressBar bar{option::Stream{stream}, option::BarWidth{32},      option::Start{""},
                    option::End{""},        option::Fill{"━"},         option::Lead{"━"},
                    option::Remainder{"─"}, option::MaxProgress{1000}, option::ShowPercentage{false}};
    bar.set_progress(size_t(share * 1000.0));
    auto text = stream.str();
    std::erase_if(text, [](char c) { return c == '\r' || c == '\n'; });
    while (!text.empty() && text.back() == ' ') text.pop_back();
    return text;
}

std::string clock(double seconds) {
    const auto total = uint64_t(seconds + 0.5);
    return total >= 3600 ? std::format("{}:{:02}:{:02}", total / 3600, total / 60 % 60, total % 60)
                         : std::format("{:02}:{:02}", total / 60, total % 60);
}

}

std::string Progress::line(const Lattice::TextTheme& theme, double rate) const {
    static constexpr std::array<std::string_view, 10> Frames{"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto frame = Frames[std::chrono::duration_cast<std::chrono::milliseconds>(now).count() / 80 % Frames.size()];
    const double share = total ? double(std::min(done, total)) / double(total) : 0.0;
    const auto bar = cells(share);
    const size_t filled = std::min(bar.find("─"), bar.size());
    const auto head = finished() ? std::string("<ok>✓</>") : std::format("<a2>{}</>", frame);

    using Lattice::TextMarkup::escape;
    auto text = std::format("{} <ok>{}</><mut>{}</> <light>{:>3.0f}% {}/{} <mut>{}</>", head,
                            bar.substr(0, filled), bar.substr(filled), share * 100.0, done, total, escape(unit));
    if (rate > 0.0)
        text += rate >= 1000.0 ? std::format(" · {:.1f} <mut>k/s</>", rate / 1000.0)
                               : std::format(" · <mut>{:.0f}/s</>", rate);
    if (!finished())
        text += std::format(" · <mut>eta </><light>{}</>", rate > 0.0 ? clock(double(total - done) / rate) : "--:--");
    return Lattice::TextFormatter::format(theme, "{}", text).render();
}
}
