/* the rule "key in the car, or car on" (src/service/car_guard.h). PC: gcc -Wall -Wextra tests/test_car_guard.c && ./a.out */
#include "../src/service/car_guard.h"

static int bad;
#define T(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); bad = 1; } } while (0)
#define KP(r, s, a) "{\"keyPosition\":{\"running\":" #r ",\"starting\":" #s ",\"accessory\":" #a "}}"

int main(void)
{
    struct car_guard g = {0};
    const char* in = "# key inside\n02 .. .. .. .. .. ..\n05 01 00 00 00 00 00\r\n";
    const char *inside = "02 01 00 00 00 00 ff\n", *outside = "03 01 00 00 00 00 ff\n";
    /* the four situations */
    T(guard_allows(&g, 1000, KP(0, 0, 0), outside, in));      /* off, key not inside: 3 s, then no */
    T(guard_allows(&g, 3999, KP(0, 0, 0), outside, in));
    T(!guard_allows(&g, 4000, KP(0, 0, 0), outside, in));
    T(!guard_allows(&g, 5000, KP(0, 0, 1), outside, in));     /* radio position alone is not "on" */
    T(guard_allows(&g, 6000, KP(0, 0, 1), inside, in));       /* off, key inside */
    T(guard_allows(&g, 99000, KP(0, 0, 0), inside, in));
    T(guard_allows(&g, 100000, KP(1, 0, 1), "", in));         /* on, key dead: nothing found */
    T(guard_allows(&g, 200000, KP(1, 0, 1), outside, in));    /* on, key outside */
    /* start: the ignition blinks */
    T(guard_allows(&g, 201000, KP(0, 1, 0), outside, in));
    T(guard_allows(&g, 202000, KP(0, 0, 0), outside, in));
    T(guard_allows(&g, 203000, KP(1, 0, 1), outside, in));
    T(g.bad_since == 0);
    /* unknown ignition counts as on; unknown key or no patterns as not inside */
    T(guard_car_on("") && guard_car_on("{\"error\":400}") && !guard_car_on(KP(0, 0, 1)));
    T(!guard_key_inside("", in) && !guard_key_inside(inside, "") && !guard_key_inside("", ""));
    T(guard_key_inside("05 01 00 00 00 00 00\n", in));
    T(!guard_key_inside("05 01 00 00 00 00 01\n", in));
    T(!guard_key_inside("02 01\n", in) && !guard_key_inside(inside, "02\n") && !guard_key_inside(inside, "\n\n"));
    puts(bad ? "FAILED" : "ok");
    return bad;
}
