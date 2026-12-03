#include <lattice-test/Tests.hpp>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <tuple>
#include <wgui/GroupBounds.hpp>
#include <wgui/Layout.hpp>

using nlohmann::json;

TEST(Wgui_LayoutResolvesNamedAreasAndWeights, Lattice::Fixture) {
    const auto document = R"({
        "Wgui": {"layout": {
            "LayoutWindow": {"main": {
                "root": "workspace",
                "backgrounds": ["scene"],
                "splits": {"workspace": {"axis": "columns", "areas": ["scene", "details"], "weights": [7, 3]}}
            }},
            "LayoutGroup": {"details": {"tabs": "title"}}
        }}
    })"_json;
    const auto layout = Wgui::parseLayout(document);
    const auto& root = layout.at("windows").at(0).at("root");
    CHECK(root.at("axis") == "columns");
    const auto& areas = root.at("children");
    REQUIRE(areas.size() == 2);
    CHECK(areas.at(0).at("background") == true);
    CHECK(areas.at(0).at("weight") == 7);
    CHECK(areas.at(1).at("group") == "details");
    CHECK(areas.at(1).at("tabs") == "title");
    CHECK(areas.at(1).at("weight") == 3);
}

TEST(Wgui_LayoutRejectsCyclesAndUnknownAreas, Lattice::Fixture) {
    auto document = R"({
        "Wgui": {"layout": {"LayoutWindow": {"main": {
            "root": "loop",
            "splits": {"loop": {"axis": "rows", "areas": ["loop"]}}
        }}}}
    })"_json;
    auto& areas = document["Wgui"]["layout"]["LayoutWindow"]["main"]["splits"]["loop"]["areas"];
    for (const auto* name : {"loop", "missing"}) {
        areas[0] = name;
        bool rejected = false;
        try {
            Wgui::parseLayout(document);
        } catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected);
    }
}

TEST(Wgui_LayoutCapturesAreaGeometryAndStyle, Lattice::Fixture) {
    const auto windows = R"([{"name": "main"}, {"name": "aux"}])"_json;
    const auto groups = R"([
        {"name":"tools","window":"aux","left":0,"top":0,"right":1,"bottom":1,"tabs":"standard","edge":"top","collapsed":{}},
        {"name":"navigation","window":"main","left":0,"top":0.2,"right":0.25,"bottom":1,"tabs":"icons","edge":"left",
         "collapsed":{"axis":"x","size":300,"trailing":false}},
        {"name":"activity","window":"main","left":0.25,"top":0,"right":1,"bottom":1,"links":{"left":"navigation.right"},"tabs":"standard","edge":"top","collapsed":{}}
    ])"_json;
    const auto preset = R"({"windows":[{"name":"aux","monitor":"secondary"}]})"_json;
    const auto document = Wgui::captureLayout(preset, windows, groups);
    const auto layout = Wgui::parseLayout(document);
    const auto& restored = layout.at("windows");
    CHECK(restored.at(0).at("monitor") == "secondary");
    CHECK(restored.at(0).at("rects").at(0).at("group") == "tools");
    REQUIRE(restored.at(1).at("rects").size() == 2);
    CHECK(restored.at(1).at("rects").at(1).at("top") == groups.at(1).at("top"));
    CHECK(restored.at(1).at("rects").at(1).at("right") == groups.at(1).at("right"));
    CHECK(restored.at(1).at("rects").at(0).at("links").at("left") == "navigation.right");
    CHECK(restored.at(1).at("rects").at(0).at("left") == groups.at(1).at("right"));
    CHECK(restored.at(1).at("rects").at(1).at("collapsed") == groups.at(1).at("collapsed"));
}

TEST(Wgui_LayoutSideRangeUsesNeighborThenSharedMinimum, Lattice::Fixture) {
    std::array groups{
        Wgui::GroupBounds{{0.0, 0.0, 0.3, 1.0}, {false, false, true, false}},
        Wgui::GroupBounds{{0.6, 0.0, 1.0, 1.0}, {}},
    };
    auto [min, max] = Wgui::groupSideRange(groups, 0, 0.125);
    CHECK(min == 0.125);
    CHECK(max == 0.6);

    groups[0].sides[2] = 0.6;
    groups[1].moves[0] = true;
    std::tie(min, max) = Wgui::groupSideRange(groups, 0, 0.125);
    CHECK(min == 0.125);
    CHECK(max == 0.875);
}

TEST(Wgui_LayoutSideRangeIgnoresCornerContact, Lattice::Fixture) {
    const std::array groups{
        Wgui::GroupBounds{{0.0, 0.0, 0.5, 0.3}, {false, false, false, true}},
        Wgui::GroupBounds{{0.5, 0.6, 1.0, 1.0}, {}},
    };
    const auto [min, max] = Wgui::groupSideRange(groups, 1, 0.125);
    CHECK(min == 0.125);
    CHECK(max == 1.0);
}

TEST(Wgui_LayoutSideContactRequiresAFacingSpanAtTheSameCoordinate, Lattice::Fixture) {
    const Wgui::GroupBounds left{{0, 0, 0.6, 0.6}, {}};
    const Wgui::GroupBounds adjacent{{0.6, 0.3, 1, 1}, {}};
    const Wgui::GroupBounds corner{{0.6, 0.6, 1, 1}, {}};
    const Wgui::GroupBounds gap{{0.61, 0.3, 1, 1}, {}};
    CHECK(Wgui::touchesSide(left, adjacent, 2));
    CHECK(Wgui::touchesSide(adjacent, left, 0));
    CHECK(!Wgui::touchesSide(left, corner, 2));
    CHECK(!Wgui::touchesSide(left, gap, 2));
}
