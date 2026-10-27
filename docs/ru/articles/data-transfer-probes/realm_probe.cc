#include <realm.h>
#include <cassert>
#include <cstdio>
#include <map>
#include <vector>
using namespace Realm;
int main(int argc, char** argv) {
    Runtime rt;
    assert(rt.init(&argc, &argv));
    Memory memory =
        Machine::MemoryQuery(Machine::get_machine()).only_kind(Memory::SYSTEM_MEM).has_capacity(1024).first();
    assert(memory.exists());
    Rect<1, int> bounds(Point<1, int>(0), Point<1, int>(7));
    std::map<FieldID, size_t> fields{{1, sizeof(int)}};
    RegionInstance source, target, frozen;
    for (RegionInstance* p : {&source, &target, &frozen})
        RegionInstance::create_instance(*p, memory, bounds, fields, 1, ProfilingRequestSet()).external_wait();
    AffineAccessor<int, 1, int> a(source, 1), b(target, 1), c(frozen, 1);
    for (int i = 0; i < 8; ++i) {
        a[Point<1, int>(i)] = i;
        b[Point<1, int>(i)] = -1;
    }
    const auto copy = [&](RegionInstance from, RegionInstance to, Rect<1, int> region, Event wait = Event::NO_EVENT) {
        std::vector<CopySrcDstField> src(1), dst(1);
        src[0].set_field(from, 1, sizeof(int));
        dst[0].set_field(to, 1, sizeof(int));
        return IndexSpace<1, int>(region).copy(src, dst, ProfilingRequestSet(), wait);
    };
    UserEvent gate = UserEvent::create_user_event();
    Event copied = copy(source, target, bounds, gate);
    assert(!copied.has_triggered());
    for (int i = 0; i < 8; ++i) assert(b[Point<1, int>(i)] == -1);
    gate.trigger();
    copied.external_wait();
    for (int i = 0; i < 8; ++i) assert(b[Point<1, int>(i)] == i);
    puts("PASS: external code uses memory/copy/events without registering tasks");
    puts("PASS: explicit precondition delays copy until producer event");
    copy(target, frozen, bounds).external_wait();
    a[Point<1, int>(2)] = 99;
    a[Point<1, int>(5)] = 55;
    assert(b[Point<1, int>(2)] == 2);
    copy(source, target, Rect<1, int>(Point<1, int>(2), Point<1, int>(3))).external_wait();
    for (int i = 0; i < 8; ++i) assert(b[Point<1, int>(i)] == (i == 2 ? 99 : i));
    assert(c[Point<1, int>(2)] == 2);
    puts("PASS: region copy changes only selected rows; separate instance retains old version");
    source.destroy();
    target.destroy();
    frozen.destroy();
    rt.shutdown();
    return rt.wait_for_shutdown();
}
