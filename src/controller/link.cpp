// nbt_knob: the line to the CarPlay session, the controller's MOST messages, long BACK
#include "knob.hpp"

namespace knob {

volatile sig_atomic_t g_stop = 0;

void onSignal(int) { g_stop = 1; }

const char* g_fifo = NBT_RAM_NATIVE_INPUT_FIFO;

static int g_fd = -1;

pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;

unsigned g_sent = 0, g_dropped = 0;

void forward(const char* line, size_t n) {
    // DSI callback thread: never block (non-blocking FIFO, a full or absent reader just drops the event)
    pthread_mutex_lock(&g_mx);
    if (g_fd < 0) g_fd = open(g_fifo, O_WRONLY | O_NONBLOCK);
    if (g_fd >= 0 && write(g_fd, line, n) == (ssize_t)n) ++g_sent;
    else {
        ++g_dropped;
        if (g_fd >= 0 && errno != EAGAIN) { close(g_fd); g_fd = -1; }
    }
    pthread_mutex_unlock(&g_mx);
}

long long nowMs() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000; }

// --- BACK after a tilt right (split-screen mode), see the header ---
pthread_mutex_t g_backMx = PTHREAD_MUTEX_INITIALIZER;

uint16_t g_ccsSrc = 0, g_ccsDst = 0;   // addresses of the controller's last C20

// Controller messages in iDrive (HmiMain3D CHmiCCSController::onCCSPushButton, disassembled 2026-11-19): the counter is
// not checked for sequence. A C20 is dropped when its counter is ff or when the controller is not "alive" yet (no
// message since HMI start); either case marks it alive and makes iDrive send the rotary encoder config again. Other
// drops: sender / receiver not 01 / 1D, HMI power state not 3..5, key state unchanged (press while pressed).
// nbt_knob asks the controller for its counter at start (Get, E5/01 fkt C20, to 3002 from our own device), only to
// know whether the controller has sent anything yet (answer ff: nothing since boot).
uint16_t g_selfDev = 0;

bool g_counterKnown = false;

uint8_t g_ccsCounter = 0;              // its last counter

// our own C20 (sendHmiKey: MENU / BACK for the HMI plugin) comes back here with our own device as its source (car
// 2026-11-19: 2032): while they can still come back, a C20 does not change the controller's addresses or counter
long long g_ownC20Until = 0;

const char* g_ownKey = "";   // the key sendHmiKey sent last ("MENU" / "BACK"), see ownKey

E5Msg g_e5 = {false, 0, 0, 0, 0, 0, 0, {0}};

uint16_t g_ctrlSrc = 0;   // the controller's source address, from its knob turns

int g_ctrlProto = 0;      // 1: C10 turns, C20 keys; 2: C46 turns, C47 / C4F keys

// the CarPlay picture is on screen AND a phone session runs (NAV's audio action)
bool aaActive() { return access(NBT_RAM_HIDDEN, F_OK) != 0 && sessionRunning(); }

static void onC20(const nbt::most::View& m, void*) {
    if (m.len < 7) return;
    pthread_mutex_lock(&g_backMx);
    if (g_selfDev && m.dst == g_selfDev) {   // the answer to our Get: only its counter
        const bool fresh = !g_counterKnown;
        if (m.data[2] != 0xFF) { g_ccsCounter = m.data[2]; g_counterKnown = true; }
        pthread_mutex_unlock(&g_backMx);
        if (fresh) printf("[Knob] controller answered the Get (from %04X): counter %02x%s\n", m.src, m.data[2],
                          m.data[2] == 0xFF ? " (none)" : "");
        return;
    }
    const long long tm = nowMs();
    if (m.data[2] != 0xFF && tm >= g_ownC20Until) {
        g_ccsSrc = m.src; g_ccsDst = m.dst; g_ccsCounter = m.data[2]; g_counterKnown = true;
    }
    pthread_mutex_unlock(&g_backMx);
}

// every E5 message, first (see g_e5): remembered for the key events CcsInput makes of it; the controller learned from
// its first knob turn; C20 from instance 01 to onC20 as before
void onE5(const nbt::most::View& m, void* user) {
    g_e5.valid = true;
    g_e5.src = m.src; g_e5.dst = m.dst; g_e5.fkt = m.fkt; g_e5.inst = m.inst; g_e5.op = m.op;
    g_e5.len = (uint8_t)(m.len < 255 ? m.len : 255);
    memset(g_e5.d, 0, sizeof(g_e5.d));
    if (m.data) memcpy(g_e5.d, m.data, m.len < sizeof(g_e5.d) ? m.len : sizeof(g_e5.d));
    if (!g_ctrlProto && m.op == 0xC && m.data && !(g_selfDev && m.src == g_selfDev)) {
        if (m.fkt == 0xC10 && m.len >= 7 && m.data[2] != 0xFF && m.data[5] == 0x1E) g_ctrlProto = 1;
        else if (m.fkt == 0xC46 && m.len >= 5) g_ctrlProto = 2;
        if (g_ctrlProto) {
            g_ctrlSrc = m.src;
            printf("[Knob] controller: knob turns from %04X (%s): only its keys count\n", m.src,
                   g_ctrlProto == 1 ? "C10, keys in C20" : "C46, keys in C47 / C4F");
        }
    }
    if (m.inst == 0x01 && m.fkt == 0xC20 && m.op == 0xC) onC20(m, user);
}

uint8_t nextCounter(uint8_t c) { c = (uint8_t)(c + 1); return c == 0xFF ? 0 : c; }   // 0xFF = "ignore" (firmware)

// hard key message as the controller sends it; sensor bit = slot of ccs_decoder.hpp (0x01 MENU, 0x02 BACK, ...)
nbt::most::Msg hardKeyMsg(uint16_t src, uint16_t dst, uint8_t counter, bool down, uint8_t bit) {
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;      // vehicle-tested
    m.dst = dst; m.src = src; m.fblock = 0xE5; m.inst = 0x01; m.fkt = 0xC20; m.opType = 0xC; m.hdrTag = 0xFFFFu;
    const uint8_t d[7] = { 0x01, 0x1D, counter, (uint8_t)(down ? 1 : 0), 0x00, 0x00, bit };
    m.data.assign(d, d + 7);
    return m;
}

// counter ff, status 3 (no change): dropped by iDrive, which marks the controller alive (see g_selfDev)
nbt::most::Msg rebaseMsg(uint16_t src, uint16_t dst) {
    nbt::most::Msg m = hardKeyMsg(src, dst, 0xFF, false, 0x00);
    m.data[3] = 0x03;
    return m;
}

}  // namespace knob
