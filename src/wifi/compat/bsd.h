/* What FreeBSD's kernel and net80211 gave the rtwn chip files that are compiled here unchanged: types for the driver's
 * softc (if_rtwnvar.h) and the few calls they make. One hostap port, 2.4 GHz, 20 MHz, software crypto.
 * SPDX-License-Identifier: BSD-2-Clause */
#ifndef NBT_BSD_COMPAT_H
#define NBT_BSD_COMPAT_H
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char u_char;
typedef unsigned int u_int;
typedef void* device_t;
#define __packed __attribute__((packed))
#define __aligned(n) __attribute__((aligned(n)))
#define __unused __attribute__((unused))
#define __predict_false(x) (x)
#define __FBSDID(x)
/* QNX's gcc 4.4 has no _Static_assert (FreeBSD's headers use it): a negative array size when x is false */
#if defined(__GNUC__) && (__GNUC__ < 4 || (__GNUC__ == 4 && __GNUC_MINOR__ < 6))
#define _Static_assert(x, msg) CTASSERT(x)
#endif
#define CTASSERT(x) CTASSERT_(x, __LINE__)
#define CTASSERT_(x, line) CTASSERT__(x, line)
#define CTASSERT__(x, line) typedef char ctassert_##line[(x) ? 1 : -1] __attribute__((unused))
#define NBBY 8
#define nitems(x) (sizeof(x) / sizeof((x)[0]))
#define howmany(x, y) (((x) + ((y) - 1)) / (y))
#define roundup2(x, y) (((x) + ((y) - 1)) & (~((y) - 1)))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define KASSERT(e, m) ((void)0)

/* x86: little endian */
#ifdef __QNX__   /* no <endian.h> */
#define htole16(x) ((uint16_t)(x))
#define htole32(x) ((uint32_t)(x))
#define htole64(x) ((uint64_t)(x))
#define le16toh(x) ((uint16_t)(x))
#define le32toh(x) ((uint32_t)(x))
#define le64toh(x) ((uint64_t)(x))
#else
#include <endian.h>
#endif
static inline uint16_t le16dec(const void* p) { const uint8_t* b = p; return (uint16_t)(b[0] | b[1] << 8); }
static inline uint32_t le32dec(const void* p)
{
    const uint8_t* b = p;
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}
static inline void le16enc(void* p, uint16_t v) { uint8_t* b = p; b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static inline void le32enc(void* p, uint32_t v) { le16enc(p, (uint16_t)v); le16enc((uint8_t*)p + 2, (uint16_t)(v >> 16)); }
static inline int rtwn_fls(int mask) { int bit = 0; for (; mask; mask = (int)((unsigned)mask >> 1)) ++bit; return bit; }
#define fls(x) rtwn_fls(x)

/* the kernel's malloc(9): zeroed */
typedef int malloc_type_t;
#define MALLOC_DECLARE(t) extern malloc_type_t t
#define M_WAITOK 1
#define M_NOWAIT 2
#define M_ZERO 4
static inline void* bsd_alloc(size_t n) { return calloc(1, n); }
static inline void bsd_free(void* p) { free(p); }
#define malloc(n, type, flags) bsd_alloc(n)
#define free(p, type) bsd_free(p)

void rtwn_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
#define device_printf(dev, ...) rtwn_log(__VA_ARGS__)
#define ic_printf(ic, ...) rtwn_log(__VA_ARGS__)

/* one thread drives the chip (nbt_wifi): no locks, no timers */
struct mtx { int unused; };
struct callout { int unused; };
struct task { int unused; };
struct timeout_task { int unused; };
#define mtx_lock(m) ((void)0)
#define mtx_unlock(m) ((void)0)
#define mtx_assert(m, w) ((void)0)
#define hz 1000
#define callout_reset(c, t, f, a) ((void)0)
#define callout_stop(c) ((void)0)

/* firmware(9): nbt_wifi reads the file, the glue hands it over */
struct firmware { const void* data; size_t datasize; unsigned version; };
#define FIRMWARE_UNLOAD 1
const struct firmware* firmware_get(const char* name);
void firmware_put(const struct firmware* fw, int flags);

/* mbufs: the chip files only pass them on */
struct mbuf { uint8_t* m_data; int m_len; struct { int len; } m_pkthdr; };
struct mbufq { int unused; };
#define mtod(m, t) ((t)(m)->m_data)
static inline void m_freem(struct mbuf* m) { (void)m; }

/* ---- net80211 ---- */
#define IEEE80211_ADDR_LEN 6
#define IEEE80211_ADDR_COPY(d, s) memcpy(d, s, IEEE80211_ADDR_LEN)
#define IEEE80211_ADDR_EQ(a, b) (memcmp(a, b, IEEE80211_ADDR_LEN) == 0)
#define IEEE80211_WEP_NKID 4
#define WME_NUM_AC 4
#define WME_AC_BE 0
#define WME_AC_BK 1
#define WME_AC_VI 2
#define WME_AC_VO 3
struct wmeParams {
    uint8_t wmep_acm, wmep_aifsn, wmep_logcwmin, wmep_logcwmax;
    uint16_t wmep_txopLimit;
    uint8_t wmep_noackPolicy;
};

#define IEEE80211_CHAN_2GHZ 0x00000080
#define IEEE80211_CHAN_5GHZ 0x00000100
struct ieee80211_channel { uint32_t ic_flags; uint16_t ic_freq; uint8_t ic_ieee, ic_extieee, ic_vht_ch_freq1; };
#define IEEE80211_IS_CHAN_2GHZ(c) (((c)->ic_flags & IEEE80211_CHAN_2GHZ) != 0)
#define IEEE80211_IS_CHAN_5GHZ(c) (((c)->ic_flags & IEEE80211_CHAN_5GHZ) != 0)
#define IEEE80211_IS_CHAN_VHT(c) 0
#define IEEE80211_IS_CHAN_VHT40(c) 0
#define IEEE80211_IS_CHAN_VHT80(c) 0
#define IEEE80211_IS_CHAN_HT40(c) 0
#define IEEE80211_IS_CHAN_HT40U(c) 0
#define IEEE80211_IS_CHAN_HT40D(c) 0
#define IEEE80211_IS_CHAN_HT20(c) 1
#define IEEE80211_IS_CHAN_HT(c) 1
#define IEEE80211_IS_CHAN_B(c) 0
#define IEEE80211_IS_CHAN_G(c) 1
#define IEEE80211_IS_CHAN_ANYG(c) 1

enum ieee80211_opmode { IEEE80211_M_IBSS, IEEE80211_M_STA, IEEE80211_M_WDS, IEEE80211_M_AHDEMO, IEEE80211_M_HOSTAP,
                        IEEE80211_M_MONITOR, IEEE80211_M_MBSS };
enum ieee80211_state { IEEE80211_S_INIT, IEEE80211_S_SCAN, IEEE80211_S_AUTH, IEEE80211_S_ASSOC, IEEE80211_S_CAC,
                       IEEE80211_S_RUN, IEEE80211_S_CSA, IEEE80211_S_SLEEP };
struct ieee80211com;
struct ieee80211vap { struct ieee80211com* iv_ic; int iv_opmode, iv_state; uint8_t iv_myaddr[IEEE80211_ADDR_LEN]; int iv_flags; struct ieee80211_node* iv_bss; };
struct ieee80211_node { struct ieee80211vap* ni_vap; uint8_t ni_macaddr[IEEE80211_ADDR_LEN]; uint16_t ni_associd; struct ieee80211_channel* ni_chan; };
struct ieee80211_scan_state;
struct ieee80211_key { int wk_flags; };
struct ieee80211_bpf_params { int unused; };
struct ieee80211com {
    uint8_t ic_macaddr[IEEE80211_ADDR_LEN];
    struct ieee80211_channel* ic_curchan;
    int ic_flags, ic_promisc, ic_allmulti, ic_opmode;
    void (*ic_scan_start)(struct ieee80211com*);
    void (*ic_scan_end)(struct ieee80211com*);
    void* ic_softc;
    int ic_txpowlimit;
};
#define IEEE80211_F_PMGTON 0x00000800
#define IEEE80211_CHAN_ANYC ((struct ieee80211_channel*)(uintptr_t)-1)
#define IEEE80211_RATE_MCS 0x80
#define IEEE80211_RATE_VAL 0x7f
struct ieee80211_rate_table { int rateCodeToIndex[256]; struct { uint8_t dot11Rate; uint8_t ctlRateIndex; } info[64]; };
#define IEEE80211_F_SHSLOT 0x00020000
#define IEEE80211_F_SHPREAMBLE 0x00040000

struct ieee80211_rx_stats {
    uint32_t r_flags, c_pktflags, c_phytype;
    uint16_t c_freq;
    uint8_t c_ieee, c_rate, c_width;
    int16_t c_rssi, c_nf;
    uint64_t c_rx_tsf;
};
struct ieee80211_radiotap_header { uint8_t it_version, it_pad; uint16_t it_len; uint32_t it_present; };
#endif
