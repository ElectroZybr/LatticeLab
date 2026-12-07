#include "PackageFormat.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string_view>
#include <vector>

namespace Console {

namespace {

using Lattice::TextMarkup::escape;

struct DepEntry {
    std::string id;
    std::string requirement;
};

struct ImplEntry {
    std::string api;
    std::string name;
};

struct InstanceEntry {
    int64_t node = 0;
    std::string name;
    std::string path;
    bool service = false;
    bool host = false;
    std::string serviceState;
    std::string serviceDetail;
};

struct PackageEntry {
    std::string id;
    std::string name;
    std::string description;
    std::string author;
    std::string license;
    std::string homepage;
    std::string version;
    std::string kernelApi;
    std::string path;
    bool hasLibrary = false;
    bool hasComposition = false;
    bool enabled = false;
    std::string status;
    std::string reason;
    std::vector<DepEntry> dependencies;
    std::vector<std::string> requiredBy;
    std::vector<ImplEntry> implementations;
    std::vector<InstanceEntry> instances;
};

const Lattice::Value* field(const Lattice::Object& object, std::string_view key) {
    const auto it = object.find(std::string(key));
    return it == object.end() ? nullptr : &it->second;
}

std::string stringField(const Lattice::Object& object, std::string_view key) {
    const auto* value = field(object, key);
    return value && value->is<std::string>() ? value->require<std::string>() : std::string{};
}

bool boolField(const Lattice::Object& object, std::string_view key) {
    const auto* value = field(object, key);
    return value && value->is<bool>() ? value->require<bool>() : false;
}

void parsePackageLists(const Lattice::Object& obj, PackageEntry& entry) {
    if (const auto* deps = field(obj, "dependencies"); deps && deps->is<Lattice::Array>()) {
        for (const auto& item : deps->require<Lattice::Array>()) {
            if (!item.is<Lattice::Object>()) continue;
            const auto& depObj = item.require<Lattice::Object>();
            entry.dependencies.push_back({stringField(depObj, "id"), stringField(depObj, "requirement")});
        }
    }
    if (const auto* reqBy = field(obj, "requiredBy"); reqBy && reqBy->is<Lattice::Array>()) {
        for (const auto& item : reqBy->require<Lattice::Array>())
            if (item.is<std::string>()) entry.requiredBy.push_back(item.require<std::string>());
    }
    if (const auto* impls = field(obj, "implementations"); impls && impls->is<Lattice::Array>()) {
        for (const auto& item : impls->require<Lattice::Array>()) {
            if (!item.is<Lattice::Object>()) continue;
            const auto& implObj = item.require<Lattice::Object>();
            entry.implementations.push_back({stringField(implObj, "api"), stringField(implObj, "name")});
        }
    }
    if (const auto* insts = field(obj, "instances"); insts && insts->is<Lattice::Array>()) {
        for (const auto& item : insts->require<Lattice::Array>()) {
            if (!item.is<Lattice::Object>()) continue;
            const auto& instObj = item.require<Lattice::Object>();
            const auto* nodeVal = field(instObj, "node");
            entry.instances.push_back({
                .node = nodeVal && nodeVal->is<int64_t>() ? nodeVal->require<int64_t>() : 0,
                .name = stringField(instObj, "name"),
                .path = stringField(instObj, "path"),
                .service = boolField(instObj, "service"),
                .host = boolField(instObj, "host"),
                .serviceState = stringField(instObj, "serviceState"),
                .serviceDetail = stringField(instObj, "serviceDetail"),
            });
        }
    }
}

std::optional<PackageEntry> parsePackage(const Lattice::Value& value) {
    if (!value.is<Lattice::Object>()) return std::nullopt;
    const auto& obj = value.require<Lattice::Object>();
    if (!field(obj, "id") || !field(obj, "version") || !field(obj, "status") || !field(obj, "hasLibrary") ||
        !field(obj, "hasComposition") || !field(obj, "dependencies") || !field(obj, "instances"))
        return std::nullopt;

    PackageEntry entry{
        .id = stringField(obj, "id"),
        .name = stringField(obj, "name"),
        .description = stringField(obj, "description"),
        .author = stringField(obj, "author"),
        .license = stringField(obj, "license"),
        .homepage = stringField(obj, "homepage"),
        .version = stringField(obj, "version"),
        .kernelApi = stringField(obj, "kernelApi"),
        .path = stringField(obj, "path"),
        .hasLibrary = boolField(obj, "hasLibrary"),
        .hasComposition = boolField(obj, "hasComposition"),
        .enabled = boolField(obj, "enabled"),
        .status = stringField(obj, "status"),
        .reason = stringField(obj, "reason"),
    };
    if (entry.id.empty()) return std::nullopt;
    parsePackageLists(obj, entry);
    return entry;
}

std::string_view statusColor(std::string_view status) noexcept {
    if (status == "loaded") return "ok";
    if (status == "unloading" || status == "queued" || status == "valid") return "a2";
    if (status == "disabled" || status == "non_checked") return "mut";
    return "err";
}

std::string_view serviceColor(std::string_view state) noexcept {
    if (state == "up") return "ok";
    if (state == "connecting" || state == "stalled") return "a2";
    if (state == "failed" || state == "lost") return "err";
    return "mut";
}

size_t utf8Width(std::string_view text) noexcept {
    size_t width = 0;
    for (unsigned char ch : text)
        if ((ch & 0xC0) != 0x80) ++width;
    return width;
}

std::string padRight(std::string_view markup, size_t visibleWidth, size_t targetWidth) {
    std::string result(markup);
    if (targetWidth > visibleWidth) result.append(targetWidth - visibleWidth, ' ');
    return result;
}

std::string formatBranchesSummary(const PackageEntry& pkg, std::string& plain) {
    if (pkg.instances.empty()) {
        plain = "—";
        return "<mut>—</>";
    }
    std::string markup;
    plain.clear();
    for (size_t i = 0; i < pkg.instances.size(); ++i) {
        const auto& inst = pkg.instances[i];
        if (i > 0) {
            markup += ", ";
            plain += ", ";
        }
        const std::string label = inst.name.empty() ? std::format("#{}", inst.node) : inst.name;
        plain += label;
        markup += escape(label);
        if (inst.host) {
            plain += " [host]";
            markup += " <a2>[host]</>";
        } else if (inst.service) {
            plain += std::format(" ({})", inst.serviceState);
            markup += std::format(" <{}>({})</>", serviceColor(inst.serviceState), escape(inst.serviceState));
        }
    }
    return markup;
}

std::string formatProvidesSummary(const PackageEntry& pkg, std::string& plain) {
    if (!pkg.reason.empty()) {
        plain = pkg.reason;
        return std::format("<err>{}</>", escape(pkg.reason));
    }
    std::vector<std::string> parts;
    if (!pkg.hasLibrary) parts.emplace_back("data-only");
    if (pkg.hasComposition) parts.emplace_back("compose");
    if (!pkg.implementations.empty()) {
        const size_t n = pkg.implementations.size();
        parts.push_back(n == 1 ? "1 impl" : std::format("{} impls", n));
    }
    if (parts.empty()) {
        plain = "—";
        return "<mut>—</>";
    }
    plain.clear();
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) plain += ", ";
        plain += parts[i];
    }
    return std::format("<mut>{}</>", escape(plain));
}

struct TableCell {
    std::string plain;
    std::string markup;
};

using TableRow = std::array<TableCell, 7>;

TableCell optionalCell(const std::string& text) {
    if (text.empty()) return {"—", "<mut>—</>"};
    return {text, std::format("<mut>{}</>", escape(text))};
}

TableRow makePackageRow(const PackageEntry& pkg) {
    std::string branchPlain, infoPlain;
    std::string branchMarkup = formatBranchesSummary(pkg, branchPlain);
    std::string infoMarkup = formatProvidesSummary(pkg, infoPlain);
    return {{
        {pkg.id, std::format("<h>{}</>", escape(pkg.id))},
        {pkg.version, std::format("<mut>{}</>", escape(pkg.version))},
        {"● " + pkg.status, std::format("<{}>● {}</>", statusColor(pkg.status), escape(pkg.status))},
        optionalCell(pkg.author),
        optionalCell(pkg.license),
        {std::move(branchPlain), std::move(branchMarkup)},
        {std::move(infoPlain), std::move(infoMarkup)},
    }};
}

std::string formatPackageList(const std::vector<PackageEntry>& packages, const Lattice::TextTheme& theme) {
    static constexpr std::array<std::string_view, 7> Headers = {"Package", "Version",  "Status", "Author",
                                                                "License", "Branches", "Info"};
    std::array<size_t, 7> widths{};
    for (size_t c = 0; c < Headers.size(); ++c) widths[c] = utf8Width(Headers[c]);

    std::vector<TableRow> rows;
    rows.reserve(packages.size());
    for (const auto& pkg : packages) {
        auto row = makePackageRow(pkg);
        for (size_t c = 0; c + 1 < row.size(); ++c) widths[c] = std::max(widths[c], utf8Width(row[c].plain));
        rows.push_back(std::move(row));
    }

    std::string out = "<a><b>";
    for (size_t c = 0; c < Headers.size(); ++c) {
        if (c > 0) out += "  ";
        out +=
            c + 1 < Headers.size() ? padRight(Headers[c], utf8Width(Headers[c]), widths[c]) : std::string(Headers[c]);
    }
    out += "<//>";

    for (const auto& row : rows) {
        out += '\n';
        for (size_t c = 0; c < row.size(); ++c) {
            if (c > 0) out += "  ";
            out += c + 1 < row.size() ? padRight(row[c].markup, utf8Width(row[c].plain), widths[c]) : row[c].markup;
        }
    }
    return TextFormatter::format(theme, "{}", out).render();
}

std::string formatDepsInline(const std::vector<DepEntry>& dependencies) {
    if (dependencies.empty()) return "<mut>—</>";
    std::string deps;
    for (size_t i = 0; i < dependencies.size(); ++i) {
        if (i > 0) deps += ", ";
        deps += escape(dependencies[i].id);
        if (!dependencies[i].requirement.empty())
            deps += std::format(" <mut>({})</>", escape(dependencies[i].requirement));
    }
    return deps;
}

void appendPackageDetails(const PackageEntry& pkg, std::string& out) {
    if (!pkg.requiredBy.empty()) {
        std::string reqBy;
        for (size_t i = 0; i < pkg.requiredBy.size(); ++i) {
            if (i > 0) reqBy += ", ";
            reqBy += escape(pkg.requiredBy[i]);
        }
        out += std::format("\n  <mut>{:<16}</> {}", "Required by:", reqBy);
    }
    if (!pkg.implementations.empty()) {
        out += "\n  <mut>Implementations:</>";
        for (const auto& impl : pkg.implementations)
            out += std::format("\n    <mut2>•</> <a2>{}</> <mut>→</> {}", escape(impl.api), escape(impl.name));
    }
    if (!pkg.instances.empty()) {
        out += "\n  <mut>Instances:</>";
        for (const auto& inst : pkg.instances) {
            out += std::format("\n    <mut2>•</> <mut2>#{}</> <h>{}</>", inst.node, escape(inst.path));
            if (inst.host) out += " <a2>[host]</>";
            if (inst.service) {
                out += std::format(" <{}>● {}</>", serviceColor(inst.serviceState), escape(inst.serviceState));
                if (!inst.serviceDetail.empty()) out += std::format(" <mut>({})</>", escape(inst.serviceDetail));
            }
        }
    }
}

std::string formatPackageInfo(const PackageEntry& pkg, const Lattice::TextTheme& theme) {
    const std::string_view color = statusColor(pkg.status);
    std::string out = std::format("<{}>●</> <h><b>{}<//> <mut>v{}</>", color, escape(pkg.id), escape(pkg.version));
    if (!pkg.name.empty() && pkg.name != pkg.id) out += std::format(" <mut>({})</>", escape(pkg.name));
    if (!pkg.description.empty()) out += std::format("\n  {}", escape(pkg.description));

    const auto row = [&](std::string_view label, std::string_view value) {
        out += std::format("\n  <mut>{:<16}</> {}", label, value);
    };
    if (!pkg.author.empty()) row("Author:", escape(pkg.author));
    if (!pkg.license.empty()) row("License:", escape(pkg.license));
    if (!pkg.homepage.empty()) row("Homepage:", std::format("<a>{}</>", escape(pkg.homepage)));
    row("Status:",
        std::format("<{}>{}</> <mut>({})</>", color, escape(pkg.status), pkg.enabled ? "enabled" : "disabled"));
    if (!pkg.reason.empty()) row("Reason:", std::format("<err>{}</>", escape(pkg.reason)));
    if (!pkg.kernelApi.empty()) row("Kernel API:", escape(pkg.kernelApi));

    const std::string kind = std::string(pkg.hasLibrary ? "native" : "data-only") +
                             (pkg.hasComposition ? ", root composition" : ", no root composition");
    row("Kind:", kind);
    if (!pkg.path.empty()) row("Path:", std::format("<mut>{}</>", escape(pkg.path)));
    row("Dependencies:", formatDepsInline(pkg.dependencies));
    appendPackageDetails(pkg, out);

    return TextFormatter::format(theme, "{}", out).render();
}

} // namespace

std::optional<std::string> formatPackageValue(const Lattice::Value& value, const Lattice::TextTheme& theme) {
    if (const auto single = parsePackage(value)) return formatPackageInfo(*single, theme);

    if (value.is<Lattice::Array>()) {
        const auto& array = value.require<Lattice::Array>();
        if (array.empty()) return std::nullopt;
        std::vector<PackageEntry> entries;
        entries.reserve(array.size());
        for (const auto& item : array) {
            auto parsed = parsePackage(item);
            if (!parsed) return std::nullopt;
            entries.push_back(std::move(*parsed));
        }
        return formatPackageList(entries, theme);
    }

    return std::nullopt;
}

} // namespace Console
