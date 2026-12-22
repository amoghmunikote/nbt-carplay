// nbt_decoder: the program's shared state
#include "decoder.h"

void* nv_method(void* obj, int index) { return (*(void***)obj)[index]; }

/* ICallback for VideoOpen: nothing to report with decoder type 0, every method returns 0 */
int callback_nothing(void) { return 0; }

void* g_callback_methods[32];

struct g_callback_t g_callback = {g_callback_methods};

struct g_opt_t g_opt = {0, 0, 1280, 480, 30, 0, 5000, 50, 0, 0, 0};

/* rows of a decoded picture that are shown */
int shown_rows(int height) { return g_opt.rows && height > g_opt.rows ? g_opt.rows : height; }

volatile sig_atomic_t g_quit;

struct g_car_t g_car;

struct g_box_t g_box = {.writing = 0, .newest = 1, .showing = 2, .lock = PTHREAD_MUTEX_INITIALIZER,
           .state = PTHREAD_COND_INITIALIZER};

/* g_box.posted is made in main(): it waits on CLOCK_MONOTONIC (the display thread's timed wait) */
clockid_t g_wait_clock = CLOCK_MONOTONIC;   /* the clock that wait really counts on (main()) */

struct g_win_t g_win = {-1, 0, 0, 0, 0, 0, 0, 1, 0};

struct g_stat_t g_stat;

/* pictures shown since the start (repeats not counted) and decoded stream size, for the frame rate overlay
 * (decoder.showfps); under g_box.lock */
unsigned long g_fps_shown;

int g_fps_w, g_fps_h;

AVCodecContext* g_dec;

AVFrame* g_frame;

struct g_hw_t g_hw;
