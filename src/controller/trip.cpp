// nbt_knob: the trip computer's values
#include "knob.hpp"

namespace knob {

pthread_mutex_t g_tripMx = PTHREAD_MUTEX_INITIALIZER;

int g_tripStartH = -1, g_tripStartM = -1, g_tripHours = -1, g_tripMin = -1, g_tripKm = -1, g_tripCons = -1, g_tripSpeed = -1;

bool g_tripDirty = false;

bool g_trip = true;

long long g_tripNextGet = 0;

unsigned be16(const uint8_t* p) { return (unsigned)p[0] << 8 | p[1]; }

static void setTrip(int& v, int x) { if (v != x) { v = x; g_tripDirty = true; } }

// the cluster's "no value" as -1 ("--" on the box): JayJay3071/nbt-android-auto#146 showed 65533 km and 409.3 L/100km,
// each 3 below its field's top (km 16 bit, hours and averages 12 bit: nbt_key.cpp); nbt_decoder only refused 4095
static int kombiVal(unsigned v, unsigned noValue) { return v >= noValue ? -1 : (int)v; }

void onTripStatus(const nbt::most::View& m, void*) {
    if (m.src != 0x0101 || m.op != 0xC) return;
    pthread_mutex_lock(&g_tripMx);
    if (m.fkt == 0x509 && m.len >= 10) {
        setTrip(g_tripSpeed, kombiVal(be16(m.data + 4), 0xFFD));
        setTrip(g_tripCons, kombiVal(be16(m.data + 8), 0xFFD));
    } else if (m.fkt == 0x510 && m.len >= 8) {
        setTrip(g_tripStartH, m.data[5] < 24 ? m.data[5] : -1);
        setTrip(g_tripStartM, m.data[6] < 60 ? m.data[6] : -1);
    } else if (m.fkt == 0x511 && m.len >= 7) {
        setTrip(g_tripHours, kombiVal(be16(m.data + 2), 0xFFD));
        setTrip(g_tripMin, m.data[4] < 60 ? m.data[4] : -1);
        setTrip(g_tripKm, kombiVal(be16(m.data + 5), 0xFFFD));
    }
    pthread_mutex_unlock(&g_tripMx);
}

}  // namespace knob
