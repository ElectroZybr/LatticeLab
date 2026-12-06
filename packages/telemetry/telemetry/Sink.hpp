#pragma once

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <string_view>

#include <lattice-tools/Exception.hpp>

#include "TimeSeries.hpp"

namespace Telemetry {

/// Extension point for streaming consumers (FileSink, remote forwarders, threshold monitors).
class SinkAPI {
public:
    virtual ~SinkAPI() = default;
    virtual void onSample(double x, double y) = 0;
    virtual void flush() {}
};

/// Snapshot export of a TimeSeries into a delimited text file (TSV by default, CSV for `.csv`).
inline void exportDelimited(const TimeSeries& series, const std::filesystem::path& path, std::string_view xHeader = "x",
                            std::string_view yHeader = "y", char delimiter = '\0') {
    if (path.empty()) throw Lattice::Exception<TimeSeries>("Export path must not be empty");
    if (delimiter == '\0') delimiter = (path.extension() == ".csv") ? ',' : '\t';
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw Lattice::Exception<TimeSeries>("Failed to open '{}' for telemetry export", path.string());

    out << xHeader << delimiter << yHeader << '\n';
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    for (size_t i = 0; i < series.size(); ++i) {
        const Sample s = series.at(i);
        out << s.x << delimiter << s.y << '\n';
    }
    if (!out) throw Lattice::Exception<TimeSeries>("Failed writing telemetry export to '{}'", path.string());
}

} // namespace Telemetry
