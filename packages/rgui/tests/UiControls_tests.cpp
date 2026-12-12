#include <lattice-test/Tests.hpp>

#include <cmath>
#include <string>
#include <vector>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Elements/ElementFormControlSelect.h>
#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/RenderInterface.h>
#include <rgui/RmlRuntime.hpp>
#include <rgui/ThemeStyle.hpp>
#include <rgui/ui/EventScope.hpp>
#include <rgui/ui/ExportWatch.hpp>
#include <rgui/ui/RowNavigation.hpp>
#include <rgui/ui/controls/Controls.hpp>

namespace {

bool approx(double a, double b, double eps = 1e-4) { return std::abs(a - b) <= eps; }

class NullRenderInterface final : public Rml::RenderInterface {
public:
    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex>, Rml::Span<const int>) override {
        return {};
    }
    void RenderGeometry(Rml::CompiledGeometryHandle, Rml::Vector2f, Rml::TextureHandle) override {}
    void ReleaseGeometry(Rml::CompiledGeometryHandle) override {}
    Rml::TextureHandle LoadTexture(Rml::Vector2i&, const Rml::String&) override { return {}; }
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte>, Rml::Vector2i) override { return {}; }
    void ReleaseTexture(Rml::TextureHandle) override {}
    void EnableScissorRegion(bool) override {}
    void SetScissorRegion(Rml::Rectanglei) override {}
};

struct SpyHost final : Rgui::PanelHost {
    std::vector<bool> locks;
    void setPointerLock(bool locked) override { locks.push_back(locked); }
};

struct UiTestEnv {
    NullRenderInterface ri;
    Rgui::RmlSession session{&ri};
    Rml::Context* ctx = nullptr;
    Rml::ElementDocument* doc = nullptr;
    Rml::Element* root = nullptr;

    UiTestEnv() {
        ctx = Rml::CreateContext("ui_controls_test", Rml::Vector2i(800, 600));
        REQUIRE(ctx != nullptr);
        doc = ctx->LoadDocumentFromMemory(
            "<rml><head><style>body{margin:0;padding:0;width:800dp;height:600dp;}div{display:block;}</style></head>"
            "<body><div id='root'></div></body></rml>");
        REQUIRE(doc != nullptr);
        Rgui::attachStylesheet(*doc, Rgui::Ui::controlsStylesheet());
        doc->Show();
        ctx->Update();
        root = doc->GetElementById("root");
        REQUIRE(root != nullptr);
    }
    ~UiTestEnv() {
        if (doc) doc->Close();
        if (ctx) Rml::RemoveContext(ctx->GetName());
    }
    void update() { ctx->Update(); }
};

struct MockModel {
    bool flag = false;
    std::string mode = "A";
    double length = 2.0; // meters
    int64_t count = 3;
    std::string style = "#336699 bold";
    double logVal = 10.0;
    int64_t revision = 1;
    std::string lengthDisplay = "mm";
};

struct MockWorld {
    Lattice::Context lctx;
    Lattice::NodeId rootId = Lattice::InvalidNodeId;
    MockModel model;

    MockWorld() {
        rootId = lctx.nodes.factory.folder(Lattice::InvalidNodeId, "root");
        ::NodeBuild root{rootId, lctx.nodes};
        auto p = root.emplace<MockModel>("Test");
        p->flag = model.flag;
        p->mode = model.mode;
        p->length = model.length;
        p->count = model.count;
        p->style = model.style;
        p->logVal = model.logVal;
        p.param("flag", &MockModel::flag);
        p.param("mode", &MockModel::mode).choices({"A", "B", "C"});
        p.param("length", &MockModel::length).unit("m");
        p.param("count", &MockModel::count);
        p.param("style", &MockModel::style);
        p.param("logVal", &MockModel::logVal).range(1.0, 1000.0);

        auto uBranch = root.branch("Units");
        auto u = uBranch.construct<MockModel>();
        u.param("revision", &MockModel::revision);
        auto sys = uBranch.emplace<MockModel>("system");
        sys.param("length", &MockModel::lengthDisplay);
        auto* sysPtr = sys.get();
        u.action<int64_t>("describe",
                          [sysPtr](MockModel&, Lattice::ActionContext& ctx, int64_t id) {
                              Lattice::Object obj;
                              if (id == 1) {
                                  obj["symbol"] = Lattice::Value{"m"};
                                  obj["displayBase"] = Lattice::Value{"m"};
                                  obj["displayPrefix"] = Lattice::Value{sysPtr->lengthDisplay == "mm" ? "m" : ""};
                              } else {
                                  obj["unknown"] = Lattice::Value{true};
                              }
                              ctx.emit(Lattice::Value{std::move(obj)});
                          },
                          {"id"});
        u.action<std::string>("resolve",
                              [](MockModel&, Lattice::ActionContext& ctx, const std::string& expr) {
                                  ctx.emit(Lattice::Value{expr == "m" ? int64_t(1) : int64_t(0)});
                              },
                              {"expr"});
        u.action<int64_t, int64_t>(
            "divide",
            [](MockModel&, Lattice::ActionContext& ctx, int64_t n, int64_t d) { ctx.emit(Lattice::Value{n + d}); },
            {"n", "d"});
        u.action<double, std::string, std::string>(
            "convert",
            [](MockModel&, Lattice::ActionContext& ctx, double v, const std::string& from, const std::string& to) {
                auto factor = [](std::string_view u) {
                    if (u == "mm") return 0.001;
                    if (u == "cm") return 0.01;
                    return 1.0;
                };
                if (from != "m" && from != "mm" && from != "cm") throw std::runtime_error("bad unit");
                if (to != "m" && to != "mm" && to != "cm") throw std::runtime_error("bad unit");
                ctx.emit(Lattice::Value{v * factor(from) / factor(to)});
            },
            {"v", "from", "to"});

        auto ps = root.emplace<MockModel>("ParamSettings");
        ps.action<std::string, std::optional<bool>>(
            "resolve",
            [](MockModel&, Lattice::ActionContext& ctx, const std::string&, std::optional<bool>) {
                Lattice::Object obj;
                obj["step"] = Lattice::Value{0.5};
                obj["sensitivity"] = Lattice::Value{0.1};
                obj["relativeSensitivity"] = Lattice::Value{false};
                obj["scale"] = Lattice::Value{std::string("log")};
                obj["min"] = Lattice::Value{1.0};
                obj["max"] = Lattice::Value{1000.0};
                ctx.emit(Lattice::Value{std::move(obj)});
            },
            {"path", "create"});
    }
    ~MockWorld() { lctx.nodes.ops.destroyBranch(rootId); }
    ExportsView exports() { return ExportsView{lctx.nodes}; }
};

void keyPress(Rml::Element* el, Rml::Input::KeyIdentifier key, int mods = 0) {
    Rml::Dictionary p;
    p["key_identifier"] = static_cast<int>(key);
    p["alt_key"] = (mods & Rml::Input::KM_ALT) != 0;
    p["shift_key"] = (mods & Rml::Input::KM_SHIFT) != 0;
    el->DispatchEvent(Rml::EventId::Keydown, p);
}

void mouseEv(Rml::Element* el, Rml::EventId id, float x, float y, int mods = 0) {
    Rml::Dictionary p;
    p["mouse_x"] = x;
    p["mouse_y"] = y;
    p["button"] = 0;
    p["alt_key"] = (mods & Rml::Input::KM_ALT) != 0;
    p["shift_key"] = (mods & Rml::Input::KM_SHIFT) != 0;
    el->DispatchEvent(id, p);
}

} // namespace

TEST(UiControls_CoreEventScopeExportWatchRowNav, Lattice::Fixture) {
    UiTestEnv env;
    MockWorld world;
    auto ex = world.exports();

    // EventScope auto-detaches on move, clear, and destroyed DOM subtree.
    {
        int hits = 0;
        auto owned = env.doc->CreateElement("button");
        auto* raw = env.root->AppendChild(std::move(owned));
        {
            Rgui::Ui::EventScope s1;
            s1.on(*raw, Rml::EventId::Click, [&](Rml::Event&) { ++hits; });
            Rgui::Ui::EventScope s2 = std::move(s1);
            CHECK(s1.empty());
            CHECK(s2.size() == 1);
            raw->Click();
            CHECK(hits == 1);
            env.root->SetInnerRML("");
        }
        CHECK(hits == 1);
    }

    // ExportWatch dirty subscription and safe findExportByPath.
    {
        auto idFlag = Rgui::Ui::findExportByPath(ex, "/Test/flag");
        auto idRev = Rgui::Ui::findExportByPath(ex, "/Units/revision");
        REQUIRE(idFlag != Lattice::InvalidExportId);
        REQUIRE(idRev != Lattice::InvalidExportId);
        CHECK(Rgui::Ui::findExportByPath(ex, "/Missing/path") == Lattice::InvalidExportId);

        Rgui::Ui::ExportWatch w;
        w.watch(ex, idFlag, idRev);
        CHECK(!w.consumeDirty());
        REQUIRE(ex.set(ex.resolveExport(idFlag), Lattice::Value{true}).ok());
        CHECK(w.consumeDirty());
        CHECK(!w.consumeDirty());
        REQUIRE(ex.set(ex.resolveExport(idRev), Lattice::Value{int64_t(2)}).ok());
        CHECK(w.consumeDirty());
    }

    // RowNavigation handles vertical/horizontal/Home/End/Esc/Enter focus.
    {
        env.root->SetInnerRML("<div class='row' style='focus:auto;tab-index:auto;'><button id='a0'>A0</button><button "
                              "id='a1'>A1</button></div>"
                              "<div class='row' style='focus:auto;tab-index:auto;'><button id='b0'>B0</button><button "
                              "id='b1'>B1</button></div>");
        env.update();
        Rgui::Ui::EventScope scope;
        int activated = 0;
        Rgui::Ui::RowNavigation nav(*env.root, scope,
                                    {.rowSelector = ".row", .onActivate = [&](Rml::Element&) { ++activated; }});
        auto* r0 = env.root->GetChild(0);
        auto* r1 = env.root->GetChild(1);
        auto* a1 = env.doc->GetElementById("a1");
        auto* b0 = env.doc->GetElementById("b0");
        auto* b1 = env.doc->GetElementById("b1");

        r0->Focus();
        keyPress(r0, Rml::Input::KI_RETURN);
        CHECK(activated == 1);
        keyPress(r0, Rml::Input::KI_DOWN);
        CHECK(env.doc->GetFocusLeafNode() == r1);
        keyPress(r1, Rml::Input::KI_RIGHT);
        CHECK(env.doc->GetFocusLeafNode() == b0);
        keyPress(b0, Rml::Input::KI_RIGHT);
        CHECK(env.doc->GetFocusLeafNode() == b1);
        keyPress(b1, Rml::Input::KI_UP);
        CHECK(env.doc->GetFocusLeafNode() == a1);
        keyPress(a1, Rml::Input::KI_ESCAPE);
        CHECK(env.doc->GetFocusLeafNode() == r0);
        keyPress(r0, Rml::Input::KI_END);
        CHECK(env.doc->GetFocusLeafNode() == r1);
        keyPress(r1, Rml::Input::KI_HOME);
        CHECK(env.doc->GetFocusLeafNode() == r0);
    }
}

TEST(UiControls_BasicControlsAndValueInputs, Lattice::Fixture) {
    UiTestEnv env;
    MockWorld world;
    auto ex = world.exports();
    Rgui::Ui::EventScope scope;

    // Icon, Buttons, Chip, Switch, Checkbox, SegmentedControl, Select.
    {
        auto* ic = Rgui::Ui::Icon(*env.root, "play.svg");
        CHECK(ic->IsClassSet("rgui-tinted"));
        auto* icColor = Rgui::Ui::Icon(*env.root, "logo.svg", true);
        CHECK(icColor->IsClassSet("rgui-color"));

        int clicks = 0;
        auto* b1 = Rgui::Ui::Button(*env.root, scope, "OK", [&] { ++clicks; });
        auto* b2 = Rgui::Ui::IconButton(*env.root, scope, "add.svg", [&] { ++clicks; });
        auto* b3 = Rgui::Ui::GhostButton(*env.root, scope, "Ghost", [&] { ++clicks; });
        auto* ch = Rgui::Ui::Chip(*env.root, scope, "Tag", true, [&] { ++clicks; });
        CHECK(ch->IsClassSet("active"));
        b1->Click();
        b2->Click();
        b3->Click();
        ch->Click();
        CHECK(clicks == 4);

        auto idFlag = Rgui::Ui::findExportByPath(ex, "/Test/flag");
        auto sw = Rgui::Ui::Switch(*env.root, scope, {}, ex, idFlag);
        CHECK(!sw.element()->IsClassSet("checked"));
        sw.element()->Click();
        CHECK(sw.element()->IsClassSet("checked"));
        CHECK(ex.value(idFlag)->get<bool>() == true);

        auto cb = Rgui::Ui::Checkbox(*env.root, scope, "Enabled", {}, ex, idFlag);
        CHECK(cb.element()->GetChild(0)->HasAttribute("checked"));
        REQUIRE(ex.set(ex.resolveExport(idFlag), Lattice::Value{false}).ok());
        CHECK(cb.watch.consumeDirty());
        cb.sync();
        CHECK(!cb.element()->GetChild(0)->HasAttribute("checked"));

        auto idMode = Rgui::Ui::findExportByPath(ex, "/Test/mode");
        auto seg = Rgui::Ui::SegmentedControl(*env.root, scope, {}, {}, ex, idMode);
        REQUIRE(seg.element()->GetNumChildren() == 3);
        CHECK(seg.element()->GetChild(0)->IsClassSet("active"));
        seg.element()->GetChild(1)->Click();
        CHECK(ex.value(idMode)->get<std::string>() == "B");

        auto sel = Rgui::Ui::Select(*env.root, scope, {}, {}, ex, idMode);
        auto* fsel = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(sel.element());
        REQUIRE(fsel != nullptr);
        CHECK(fsel->GetValue() == "B");
        REQUIRE(ex.set(ex.resolveExport(idMode), Lattice::Value{std::string("C")}).ok());
        sel.sync();
        CHECK(fsel->GetValue() == "C");
    }

    // ValueInput integrates /Units, /Units/system, &link, Enter/Escape.
    {
        CHECK(Rgui::Ui::resolveUnit(ex, "m") == 1);
        CHECK(Rgui::Ui::divideUnits(ex, 2, 3) == 5);
        auto idLen = Rgui::Ui::findExportByPath(ex, "/Test/length");
        auto idSysLen = Rgui::Ui::findExportByPath(ex, "/Units/system/length");
        auto idRev = Rgui::Ui::findExportByPath(ex, "/Units/revision");
        auto vi = Rgui::Ui::ValueInput(*env.root, scope, {}, ex, idLen);
        auto* inp = rmlui_dynamic_cast<Rml::ElementFormControlInput*>(vi.element()->GetChild(0));
        REQUIRE(inp != nullptr);
        CHECK(approx(std::stod(inp->GetValue()), 2000.0));
        CHECK(vi.element()->GetChild(1)->GetInnerRML() == "mm");

        inp->SetValue("50 cm");
        keyPress(inp, Rml::Input::KI_RETURN);
        CHECK(approx(ex.value(idLen)->get<double>(), 0.5));
        CHECK(!vi.element()->IsClassSet("invalid"));

        inp->DispatchEvent(Rml::EventId::Focus, Rml::Dictionary());
        inp->SetValue("not_a_number");
        inp->DispatchEvent(Rml::EventId::Blur, Rml::Dictionary());
        CHECK(vi.element()->IsClassSet("invalid"));
        keyPress(inp, Rml::Input::KI_ESCAPE);
        CHECK(!vi.element()->IsClassSet("invalid"));

        REQUIRE(ex.set(ex.resolveExport(idSysLen), Lattice::Value{std::string("m")}).ok());
        REQUIRE(ex.set(ex.resolveExport(idRev), Lattice::Value{int64_t(2)}).ok());
        CHECK(vi.watch.consumeDirty());
        vi.sync();
        CHECK(vi.element()->GetChild(1)->GetInnerRML() == "m");
        CHECK(approx(std::stod(inp->GetValue()), 0.5));

        inp->SetValue("&/Test/missing");
        keyPress(inp, Rml::Input::KI_RETURN);
        CHECK(vi.element()->IsClassSet("invalid"));
    }

    // NumberDrag pointer lock, 3px threshold, Alt/Shift, /ParamSettings.
    {
        SpyHost host;
        auto idLog = Rgui::Ui::findExportByPath(ex, "/Test/logVal");
        auto nd = Rgui::Ui::NumberDrag(*env.root, scope, &host, {}, ex, idLog);
        env.update();
        auto* el = nd.element();
        mouseEv(el, Rml::EventId::Mousedown, 100.f, 10.f);
        mouseEv(env.doc, Rml::EventId::Mousemove, 102.f, 10.f);
        CHECK(host.locks.empty());
        mouseEv(env.doc, Rml::EventId::Mousemove, 120.f, 10.f);
        REQUIRE(host.locks.size() == 1);
        CHECK(host.locks.back() == true);
        CHECK(approx(ex.value(idLog)->get<double>(), 12.0));
        mouseEv(env.doc, Rml::EventId::Mousemove, 120.f, 10.f, Rml::Input::KM_SHIFT);
        CHECK(approx(ex.value(idLog)->get<double>(), 30.0));
        mouseEv(env.doc, Rml::EventId::Mousemove, 110.f, 10.f, Rml::Input::KM_ALT);
        CHECK(approx(ex.value(idLog)->get<double>(), 10.0));
        mouseEv(env.doc, Rml::EventId::Mouseup, 110.f, 10.f);
        REQUIRE(host.locks.size() == 2);
        CHECK(host.locks.back() == false);
    }

    // NumberSlider linear & logarithmic scaling.
    {
        auto idLog = Rgui::Ui::findExportByPath(ex, "/Test/logVal");
        auto sLog = Rgui::Ui::NumberSlider(*env.root, scope, {}, {}, ex, idLog);
        sLog.element()->SetProperty("width", "200dp");
        env.update();
        auto* track = sLog.element()->GetChild(0);
        float left = track->GetAbsoluteLeft();
        float w = track->GetClientWidth();
        REQUIRE(w > 50.f);
        mouseEv(sLog.element(), Rml::EventId::Mousedown, left + w * 0.5f, 5.f);
        mouseEv(env.doc, Rml::EventId::Mouseup, left + w * 0.5f, 5.f);
        CHECK(approx(ex.value(idLog)->get<double>(), 31.5));

        double linVal = 0.0;
        auto sLin = Rgui::Ui::NumberSlider(*env.root, scope, {.min = 0.0, .max = 100.0, .step = 5.0},
                                           [&](double v) { linVal = v; });
        keyPress(sLin.element(), Rml::Input::KI_RIGHT);
        CHECK(approx(linVal, 5.0));
        keyPress(sLin.element(), Rml::Input::KI_END);
        CHECK(approx(linVal, 100.0));
    }

    // ColorPicker preserves Lattice::TextStyle flags and toggles popover.
    {
        auto idStyle = Rgui::Ui::findExportByPath(ex, "/Test/style");
        auto cp = Rgui::Ui::ColorPicker(*env.root, scope, {}, ex, idStyle);
        env.update();
        auto* sw = cp.element()->GetChild(0);
        auto* tx = rmlui_dynamic_cast<Rml::ElementFormControlInput*>(cp.element()->GetChild(1));
        auto* pop = cp.element()->GetChild(2);
        auto* hu = pop->GetChild(1);
        CHECK(tx->GetValue() == "#336699 bold");
        CHECK(pop->IsClassSet("hidden"));
        sw->Click();
        CHECK(!pop->IsClassSet("hidden"));

        mouseEv(hu, Rml::EventId::Mousedown, hu->GetAbsoluteLeft() + hu->GetClientWidth() * 0.333f,
                hu->GetAbsoluteTop() + 2.f);
        mouseEv(env.doc, Rml::EventId::Mouseup, 0.f, 0.f);
        auto parsed = Lattice::parseTextStyle(ex.value(idStyle)->get<std::string>());
        CHECK((parsed.flags & Lattice::TextStyle::BoldFlag) != 0);

        keyPress(cp.element(), Rml::Input::KI_ESCAPE);
        CHECK(pop->IsClassSet("hidden"));
    }
}
