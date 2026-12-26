/* Checks malum-kext/same_picture.hpp. Built and started by test_same_picture.py. */
#include "same_picture.hpp"

#include <cstdio>

using namespace malum::display;

static int g_fails = 0;
static void check(bool ok, const char *what) {
    if (ok) return;
    std::printf("FAIL %s\n", what);
    ++g_fails;
}

int main() {
    const int a = 0, b = 0;
    const Sight first{&a, 7u, &b, 3u, 10, 20, 1920u, 1080u};
    {
        SamePicture p;
        check(!p.stays(Sight{}), "the first one is drawn, whatever it is");
        check(!p.stays(first), "another one");
        int drawn = 0;
        for (int i = 0; i < 80; ++i)
            drawn += !p.stays(first);
        check(drawn == 10, "of the same ones each eighth");
    }
    const auto changed = [&](auto change, const char *what) {
        SamePicture p;
        (void)p.stays(first);
        check(p.stays(first), "the same one stays");
        Sight other = first;
        change(other);
        check(!p.stays(other), what);
        check(p.stays(other), "and then that one stays");
        check(!p.stays(first), "back again is a change, too");
    };
    changed([&](Sight &s) { s.layer = &b; }, "another surface");
    changed([](Sight &s) { ++s.layer_seed; }, "new contents");
    changed([](Sight &s) { s.cursor = nullptr; }, "no cursor");
    changed([](Sight &s) { ++s.cursor_seed; }, "the cursor's next picture");
    changed([](Sight &s) { ++s.x; }, "the cursor has moved");
    changed([](Sight &s) { --s.y; }, "up as well");
    changed([](Sight &s) { s.width = 2560u; }, "another size");
    changed([](Sight &s) { s.height = 1440u; }, "also in height");
    SamePicture p;
    (void)p.stays(first);
    p.forget();
    check(!p.stays(first), "after the screen was off");
    if (!g_fails) std::puts("ok");
    return g_fails != 0;
}
