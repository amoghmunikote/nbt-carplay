/* nbt_wifi: the RTL8188EU on USB. The chip's own code is FreeBSD's, compiled unchanged (freebsd/); this file is what
 * FreeBSD's if_rtwn.c, usb/ and r88eu_attach.c did around it, for one hostap port without net80211: the attach table,
 * the registers over USB, the start sequence (rtwn_init, in its order), the access point mode, and the Tx and Rx
 * descriptors.
 *
 * The attach table, the start sequence and the descriptors follow FreeBSD (freebsd-src c87fbaa73f68):
 * Copyright (c) 2010 Damien Bergamini, (c) 2014 Kevin Lo, (c) 2015-2016 Andriy Voskoboinyk (ISC / BSD-2-Clause).
 * The arrangement follows upstream nbt-aacp's rtwn_r21au.c (Copyright (C) 2026 Valentin Radu).
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include <sys/param.h>
#include <sys/endian.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/mbuf.h>
#include <sys/firmware.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_media.h>
#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_radiotap.h>

#include <dev/rtwn/if_rtwnreg.h>
#include <dev/rtwn/if_rtwnvar.h>
#include <dev/rtwn/if_rtwn_efuse.h>
#include <dev/rtwn/if_rtwn_fw.h>
#include <dev/rtwn/if_rtwn_ridx.h>
#include <dev/rtwn/rtl8192c/r92c.h>
#include <dev/rtwn/rtl8192c/r92c_var.h>
#include <dev/rtwn/rtl8192c/r92c_tx_desc.h>
#include <dev/rtwn/rtl8192c/r92c_rx_desc.h>
#include <dev/rtwn/rtl8188e/r88e.h>
#include <dev/rtwn/rtl8188e/r88e_priv.h>
#include <dev/rtwn/rtl8188e/r88e_reg.h>
#include <dev/rtwn/rtl8188e/r88e_fw_cmd.h>
#include <dev/rtwn/rtl8188e/r88e_tx_desc.h>
#include <dev/rtwn/rtl8188e/r88e_rx_desc.h>
#include <dev/rtwn/rtl8188e/r88e_rom_image.h>
#include <dev/rtwn/rtl8188e/usb/r88eu.h>
#include <dev/rtwn/if_rtwn_nop.h>

#include <errno.h>
#include "rtwn_r88eu.h"
#include "wifi_usb.h"

#define RTWN_DEBUG_RESET 0
#define RTWN_DEBUG_BEACON 0
#define RTWN_DEBUG_RA 0
#define RTWN_DEBUG_STATE 0
#define RTWN_DEBUG_KEY 0
#define RTWN_DPRINTF(...) ((void)0)
#define IEEE80211_FC0_SUBTYPE_SHIFT 4
#define IEEE80211_FC0_SUBTYPE_ASSOC_REQ 0x00
#define IEEE80211_FC0_SUBTYPE_ASSOC_RESP 0x10
#define IEEE80211_FC0_SUBTYPE_REASSOC_REQ 0x20
#define IEEE80211_FC0_SUBTYPE_REASSOC_RESP 0x30
#define IEEE80211_FC0_SUBTYPE_PROBE_REQ 0x40
#define IEEE80211_FC0_SUBTYPE_BAR 0x80

struct r88eu {
    struct rtwn_softc sc;          /* first: the chip code's handle is ours */
    struct wusb* usb;
    int gone;
    struct firmware fw;
    struct ieee80211_channel chan;
    struct ieee80211vap vap;
};
#define DEV(sc) ((struct r88eu*)(sc))

malloc_type_t M_RTWN_PRIV;
static struct rtwn_r88e_txpwr g_txpwr;
static struct r88eu* g_dev;        /* one stick: firmware_get has no handle */

const struct firmware* firmware_get(const char* name)
{
    (void)name;
    return g_dev && g_dev->fw.data ? &g_dev->fw : NULL;
}
void firmware_put(const struct firmware* fw, int flags) { (void)fw; (void)flags; }

/* ---- the registers: vendor request 0x05 ---- */

static int reg_io(struct rtwn_softc* sc, int in, uint16_t addr, void* buf, unsigned n)
{
    const int rc = wusb_reg(DEV(sc)->usb, in, addr, buf, n);
    if (rc == ENXIO)
        DEV(sc)->gone = 1;
    return rc;
}
static uint8_t io_read_1(struct rtwn_softc* sc, uint16_t a)
{
    uint8_t v;
    return reg_io(sc, 1, a, &v, 1) ? 0xff : v;
}
static uint16_t io_read_2(struct rtwn_softc* sc, uint16_t a)
{
    uint8_t v[2];
    return reg_io(sc, 1, a, v, 2) ? 0xffff : le16dec(v);
}
static uint32_t io_read_4(struct rtwn_softc* sc, uint16_t a)
{
    uint8_t v[4];
    return reg_io(sc, 1, a, v, 4) ? 0xffffffffu : le32dec(v);
}
static int io_write_1(struct rtwn_softc* sc, uint16_t a, uint8_t v) { return reg_io(sc, 0, a, &v, 1); }
static int io_write_2(struct rtwn_softc* sc, uint16_t a, uint16_t v)
{
    uint8_t b[2];
    le16enc(b, v);
    return reg_io(sc, 0, a, b, 2);
}
static int io_write_4(struct rtwn_softc* sc, uint16_t a, uint32_t v)
{
    uint8_t b[4];
    le32enc(b, v);
    return reg_io(sc, 0, a, b, 4);
}
static void io_delay(struct rtwn_softc* sc, int usec) { (void)sc; wusb_spin_us((unsigned)usec); }
static int io_fw_block(struct rtwn_softc* sc, const uint8_t* buf, uint16_t reg, int len)
{
    return reg_io(sc, 0, reg, (void*)buf, (unsigned)len);
}

/* ---- what usb/ and r92cu did ---- */

static int set_qmap(struct rtwn_softc* sc)   /* r92cu_set_qmap() */
{
    const unsigned n = wusb_nout(DEV(sc)->usb);
    return rtwn_write_2(sc, R92C_TRXDMA_CTRL,
                        n == 1 ? R92C_TRXDMA_CTRL_QMAP_HQ
                               : n == 2 ? R92C_TRXDMA_CTRL_QMAP_HQ_NQ : R92C_TRXDMA_CTRL_QMAP_3EP);
}

static void init_tx_agg(struct rtwn_softc* sc)   /* r92cu_init_tx_agg(), one descriptor per transfer */
{
    uint32_t reg = rtwn_read_4(sc, R92C_TDECTRL);
    reg = RW(reg, R92C_TDECTRL_BLK_DESC_NUM, 6);
    rtwn_write_4(sc, R92C_TDECTRL, reg);
}

/* management frames and beacons on the first bulk-out pipe, best-effort data on the third (with three), else the
 * first: as rtwn_usb_setup_endpoints() and upstream's nbt_wifi */
static int usb_send(struct rtwn_softc* sc, int data, const uint8_t* buf, int len)
{
    const unsigned n = wusb_nout(DEV(sc)->usb);
    const int rc = wusb_out(DEV(sc)->usb, data && n >= 3 ? 2 : 0, buf, (unsigned)len, 1000);
    if (rc == ENXIO)
        DEV(sc)->gone = 1;
    return rc;
}

#include "rtwn_common.inc"

/* rtwn_usb_tx_start(): length, offset, OWN and the checksum over the descriptor */
static void tx_finish(struct rtwn_softc* sc, uint8_t* desc, int len)
{
    struct r92c_tx_desc* txd = (struct r92c_tx_desc*)desc;
    uint16_t sum = 0;
    int i;
    txd->pktlen = htole16(len);
    txd->offset = (uint8_t)sc->txdesc_len;
    txd->flags0 |= R92C_FLAGS0_OWN;
    le16enc(desc + 28, 0);
    for (i = 0; i < R88EU_TXDESC / 2; i++)
        sum ^= le16dec(desc + 2 * i);
    le16enc(desc + 28, sum);
}

/* ---- r88eu_attach() ---- */

static void set_macaddr(struct rtwn_softc* sc, uint8_t* buf)   /* r88eu_set_macaddr(): where USB keeps it */
{
    struct r88e_rom* rom = (struct r88e_rom*)buf;
    memcpy(sc->sc_ic.ic_macaddr, rom->diff_d0.usb.macaddr, 6);
}

static void set_led(struct rtwn_softc* sc, int led, int on) { (void)sc; (void)led; (void)on; }

static void attach_methods(struct rtwn_softc* sc, struct r92c_softc* rs)
{
    rs->rs_txpwr = &g_txpwr;
    rs->rs_set_bw20 = r88e_set_bw20;
    rs->rs_get_txpower = r88e_get_txpower;
    rs->rs_set_gain = r88e_set_gain;
    rs->rs_set_rom_opts = set_macaddr;
    rs->rs_tx_enable_ampdu = r88e_tx_enable_ampdu;
    rs->rs_tx_setup_hwseq = r88e_tx_setup_hwseq;
    rs->rs_tx_setup_macid = r88e_tx_setup_macid;
    rs->rf_read_delay[0] = 10;
    rs->rf_read_delay[1] = 100;
    rs->rf_read_delay[2] = 10;
    sc->sc_priv = rs;

    sc->sc_write_1 = io_write_1;
    sc->sc_write_2 = io_write_2;
    sc->sc_write_4 = io_write_4;
    sc->sc_read_1 = io_read_1;
    sc->sc_read_2 = io_read_2;
    sc->sc_read_4 = io_read_4;
    sc->sc_delay = io_delay;
    sc->sc_fw_write_block = io_fw_block;
    sc->sc_set_qmap = set_qmap;

    sc->sc_set_chan = r92c_set_chan;
    sc->sc_rf_read = r92c_rf_read;
    sc->sc_rf_write = r88e_rf_write;
    sc->sc_check_condition = r92c_check_condition;
    sc->sc_efuse_postread = rtwn_nop_softc;
    sc->sc_efuse_preread = rtwn_nop_int_softc;
    sc->sc_parse_rom = r88e_parse_rom;
    sc->sc_set_led = set_led;
    sc->sc_power_on = r88eu_power_on;
    sc->sc_power_off = r88eu_power_off;
    sc->sc_fw_reset = r88e_fw_reset;
    sc->sc_fw_download_enable = r88e_fw_download_enable;
    sc->sc_fw_write_finish = rtwn_nop_int_softc;
    sc->sc_llt_init = r92c_llt_init;
    sc->sc_enable_mac_txrx = rtwn_nop_softc;
    sc->sc_set_page_size = r92c_set_page_size;
    sc->sc_lc_calib = r92c_lc_calib;
    sc->sc_iq_calib = r88e_iq_calib;
    sc->sc_beacon_init = r92c_beacon_init;
    sc->sc_beacon_enable = r88e_beacon_enable;
    sc->sc_temp_measure = r88e_temp_measure;
    sc->sc_temp_read = r88e_temp_read;
    sc->sc_init_tx_agg = init_tx_agg;
    sc->sc_init_rx_agg = r88eu_init_rx_agg;
    sc->sc_init_beacon_timer = r92c_init_beacon_timer;
    sc->sc_init_ampdu = rtwn_nop_softc;
    sc->sc_init_intr = r88eu_init_intr;
    sc->sc_init_edca = r92c_init_edca;
    sc->sc_init_bb = r88eu_init_bb;
    sc->sc_init_rf = r92c_init_rf;
    sc->sc_init_antsel = rtwn_nop_softc;
    sc->sc_post_init = r88eu_post_init;

    sc->mac_prog = &rtl8188e_mac[0];
    sc->mac_size = nitems(rtl8188e_mac);
    sc->bb_prog = &rtl8188e_bb[0];
    sc->bb_size = nitems(rtl8188e_bb);
    sc->agc_prog = &rtl8188e_agc[0];
    sc->agc_size = nitems(rtl8188e_agc);
    sc->rf_prog = &rtl8188e_rf[0];

    sc->name = "RTL8188EU";
    sc->fwname = "rtwn-rtl8188eufw";
    sc->fwsig = 0x88e;
    sc->fw_start_addr = R92C_FW_START_ADDR;
    sc->page_count = R88EU_TX_PAGE_COUNT;
    sc->pktbuf_count = R88E_TXPKTBUF_COUNT;
    sc->ackto = 0x40;
    sc->npubqpages = R88EU_PUBQ_NPAGES;
    sc->page_size = R92C_TX_PAGE_SIZE;
    sc->txdesc_len = R88EU_TXDESC;
    sc->efuse_maxlen = R88E_EFUSE_MAX_LEN;
    sc->efuse_maplen = R88E_EFUSE_MAP_LEN;
    sc->rx_dma_size = R88E_RX_DMA_BUFFER_SIZE;
    sc->macid_limit = R88E_MACID_MAX + 1;
    sc->macid_rpt2_max_num = 2;
    sc->cam_entry_limit = R92C_CAM_ENTRY_COUNT;
    sc->fwsize_limit = R92C_MAX_FW_SIZE;
    sc->temp_delta = R88E_CALIB_THRESHOLD;
    sc->bcn_status_reg[0] = R92C_TDECTRL;
    sc->bcn_status_reg[1] = R92C_TDECTRL;
    sc->rcr = 0;
    sc->ntxchains = 1;
    sc->nrxchains = 1;

    sc->sc_flags = RTWN_FLAG_EXT_HDR;
    sc->bcn_check_interval = 100;
    sc->sc_hwcrypto = RTWN_CRYPTO_SW;          /* WPA2 in nbt_wifi */
    sc->sc_ratectl = sc->sc_ratectl_sysctl = RTWN_RATECTL_NONE;
    sc->cur_bcnq_id = RTWN_VAP_ID_INVALID;
    sc->nvaps = sc->ap_vaps = sc->bcn_vaps = 1;
}

/* ---- the interface (rtwn_r88eu.h) ---- */

struct r88eu* r88eu_open(struct wusb* usb, const uint8_t* fw, unsigned fw_size, uint8_t mac[6])
{
    struct r88eu* d = bsd_alloc(sizeof(*d));
    struct r92c_softc* rs = bsd_alloc(sizeof(*rs));
    int error;

    if (!d || !rs)
        return NULL;
    d->usb = usb;
    d->fw.data = fw;
    d->fw.datasize = fw_size;
    d->sc.sc_ic.ic_curchan = &d->chan;
    d->sc.sc_ic.ic_txpowlimit = 100;
    d->sc.sc_ic.ic_softc = &d->sc;
    d->vap.iv_ic = &d->sc.sc_ic;
    d->vap.iv_opmode = IEEE80211_M_HOSTAP;
    g_dev = d;
    attach_methods(&d->sc, rs);

    error = rtwn_read_4(&d->sc, R92C_SYS_CFG) == 0xffffffffu ? ENXIO : rtwn_read_rom(&d->sc);
    if (error) {
        rtwn_log("the stick did not answer (%d)", error);
        r88eu_close(d);
        return NULL;
    }
    rtwn_usb_setup_queues(&d->sc);
    memcpy(mac, d->sc.sc_ic.ic_macaddr, 6);
    return d;
}

/* rtwn_init(), in its order */
int r88eu_start(struct r88eu* d, unsigned channel)
{
    struct rtwn_softc* sc = &d->sc;
    int error;

    d->chan.ic_ieee = (uint8_t)channel;
    d->chan.ic_flags = IEEE80211_CHAN_2GHZ;
    d->chan.ic_freq = (uint16_t)(2407 + 5 * channel);
    sc->sc_flags |= RTWN_STARTED;

    if ((error = rtwn_power_on(sc)) != 0) {
        rtwn_log("power on failed (%d)", error);
        return error;
    }
    if ((error = rtwn_load_firmware(sc)) != 0)
        return error;
    sc->sc_flags |= RTWN_FW_LOADED;
    sc->fwcur = 0;
    if ((error = rtwn_mac_init(sc)) != 0 || (error = rtwn_dma_init(sc)) != 0) {
        rtwn_log("MAC / DMA start failed (%d)", error);
        return error;
    }
    rtwn_usb_drop_incorrect_tx(sc);
    rtwn_write_1(sc, R92C_RX_DRVINFO_SZ, R92C_RX_DRVINFO_SZ_DEF);
    rtwn_init_intr(sc);
    rtwn_set_mode(sc, R92C_MSR_NOLINK, 0);
    rtwn_set_mode(sc, R92C_MSR_NOLINK, 1);
    if ((error = rtwn_set_macaddr(sc, sc->sc_ic.ic_macaddr, 0)) != 0)
        return error;
    rtwn_rxfilter_init(sc);
    rtwn_write_2(sc, R92C_RL, SM(R92C_RL_SRL, 0x30) | SM(R92C_RL_LRL, 0x30));
    rtwn_init_edca(sc);
    rtwn_setbits_1(sc, R92C_FWHW_TXQ_CTRL, 0, R92C_FWHW_TXQ_CTRL_AMPDU_RTY_NEW);
    rtwn_write_1(sc, R92C_ACKTO, sc->ackto);
    rtwn_init_tx_agg(sc);
    rtwn_init_rx_agg(sc);
    rtwn_init_beacon_reg(sc);
    rtwn_init_ampdu(sc);
    rtwn_setbits_1(sc, R92C_CR, 0, R92C_CR_MACTXEN | R92C_CR_MACRXEN);
    rtwn_init_bb(sc);
    rtwn_init_rf(sc);
    rtwn_set_chan(sc, &d->chan);
    rtwn_init_cam(sc);
    rtwn_init_seccfg(sc);
    rtwn_init_antsel(sc);
    rtwn_write_1(sc, R92C_HWSEQ_CTRL, R92C_TX_QUEUE_ALL);
    rtwn_write_4(sc, R92C_BAR_MODE_CTRL, 0x0201ffff);
    rtwn_write_1(sc, R92C_NAV_UPPER, 0);
    rtwn_setbits_1(sc, R92C_GPIO_MUXCFG, R92C_GPIO_MUXCFG_ENBT, 0);
    rtwn_mrr_init(sc);
    rtwn_post_init(sc);
    sc->sc_flags |= RTWN_RUNNING;
    return d->gone ? ENXIO : 0;
}

unsigned r88eu_fw_version(const struct r88eu* d) { return d->sc.fwver; }

static void media_status(struct rtwn_softc* sc, int macid, int connected)
{
    struct r88e_fw_cmd_msrrpt status;
    memset(&status, 0, sizeof(status));
    if (connected)
        status.msrb0 |= R88E_MSRRPT_B0_ASSOC;
    status.macid = (uint8_t)macid;
    if (r88e_fw_cmd(sc, R88E_CMD_MSR_RPT, &status, sizeof(status)) != 0)
        rtwn_log("cannot change the media status");
}

void r88eu_media_status(struct r88eu* d, int macid, int connected)
{
    if (connected)
        r88e_macid_enable_link(&d->sc, macid, 1);
    media_status(&d->sc, macid, connected);
    if (!connected)
        r88e_macid_enable_link(&d->sc, macid, 0);
}

/* rtwn_run() for hostap */
int r88eu_run_ap(struct r88eu* d, const uint8_t bssid[6], uint16_t interval)
{
    struct rtwn_softc* sc = &d->sc;
    const uint32_t basic = (1 << RTWN_RIDX_CCK1) | (1 << RTWN_RIDX_CCK2) | (1 << RTWN_RIDX_CCK55) |
                           (1 << RTWN_RIDX_CCK11);

    rtwn_set_mode(sc, R92C_MSR_AP, 0);
    rtwn_write_2(sc, R92C_BCN_PSR_RPT, 0xc000);
    rtwn_set_bssid(sc, bssid, 0);
    rtwn_write_2(sc, R92C_BCN_INTERVAL(0), interval);
    rtwn_write_2(sc, R92C_RXFLTMAP1, 1 << (IEEE80211_FC0_SUBTYPE_BAR >> IEEE80211_FC0_SUBTYPE_SHIFT));
    rtwn_write_2(sc, R92C_RXFLTMAP2, 0xffff);
    rtwn_write_1(sc, R92C_TXPAUSE, 0);
    rtwn_write_1(sc, R92C_DUAL_TSF_RST, R92C_DUAL_TSF_RESET(0));
    rtwn_beacon_enable(sc, 0, 1);
    rtwn_set_ack_preamble(sc);
    rtwn_set_basicrates(sc, basic);
    rtwn_set_rts_rate(sc, basic);
    rtwn_iq_calib(sc);
    return d->gone ? ENXIO : 0;
}

void r88eu_beacon_enable(struct r88eu* d, int on) { rtwn_beacon_enable(&d->sc, 0, on); }

/* rtwn_tx_beacon_check(): the chip takes the frame into its beacon queue and repeats it */
int r88eu_beacon(struct r88eu* d, const uint8_t* frame, int len)
{
    struct rtwn_softc* sc = &d->sc;
    uint8_t buf[R88EU_TXDESC + 512] __aligned(4);
    int ntries, error = 0;

    if (len > 512 - 4)
        return EINVAL;
    memset(buf, 0, R88EU_TXDESC);
    rtwn_beacon_init(sc, buf, 0);
    tx_finish(sc, buf, len);
    memcpy(buf + R88EU_TXDESC, frame, (size_t)len);

    rtwn_switch_bcnq(sc, 0);
    for (ntries = 0; ntries < 5; ntries++) {
        rtwn_reset_beacon_valid(sc, 0);
        if ((error = usb_send(sc, 0, buf, R88EU_TXDESC + len)) != 0)
            continue;
        if ((error = rtwn_check_beacon_valid(sc, 0)) == 0)
            break;
    }
    if (ntries == 5) {
        rtwn_log("cannot put the beacon into the chip (%d)", error);
        return error ? error : EIO;
    }
    return 0;
}

/* r92c_fill_tx_desc() / _raw() with a driver rate, no A-MPDU */
int r88eu_tx(struct r88eu* d, const uint8_t* frame, unsigned len, int mgmt, int mcast, unsigned ridx, int short_gi)
{
    struct rtwn_softc* sc = &d->sc;
    uint8_t buf[R88EU_TXDESC + 2400] __aligned(4);
    struct r92c_tx_desc* txd = (struct r92c_tx_desc*)buf;
    int macid = RTWN_MACID_BC, qsel = R92C_TXDW1_QSEL_MGNT, raid;

    if (len > 2400 || d->gone)
        return -1;
    memset(buf, 0, R88EU_TXDESC);
    txd->flags0 |= R92C_FLAGS0_LSG | R92C_FLAGS0_FSG;
    if (mcast) {
        txd->flags0 |= R92C_FLAGS0_BMCAST;
    } else {
        txd->txdw5 |= htole32(R92C_TXDW5_RTY_LMT_ENA);
        txd->txdw5 |= htole32(SM(R92C_TXDW5_RTY_LMT, mgmt ? 7 : 12));
        if (!mgmt) {
            macid = 2;   /* the first station (0: our own node, 1: broadcast) */
            qsel = R92C_TXDW1_QSEL_BE;
            txd->txdw2 |= htole32(R88E_TXDW2_AGGBK);
            if (RTWN_RATE_IS_HT(ridx) && short_gi)
                txd->txdw5 |= htole32(R92C_TXDW5_SGI);
        }
    }
    raid = mcast || !RTWN_RATE_IS_HT(ridx) ? R92C_RAID_11BG : R92C_RAID_11BGN;
    txd->txdw1 |= htole32(SM(R92C_TXDW1_QSEL, qsel));
    txd->txdw1 |= htole32(SM(R88E_TXDW1_MACID, macid));
    txd->txdw1 |= htole32(SM(R92C_TXDW1_RAID, raid));
    txd->txdw4 |= htole32(R92C_TXDW4_DRVRATE);
    txd->txdw5 |= htole32(SM(R92C_TXDW5_DATARATE, ridx));
    txd->txdw5 |= htole32(SM(R92C_TXDW5_DATARATE_FB_LMT, 0x1f));
    txd->txdseq |= htole16(R88E_TXDSEQ_HWSEQ_EN);   /* the chip numbers the frames */
    tx_finish(sc, buf, (int)len);
    memcpy(buf + R88EU_TXDESC, frame, len);
    return usb_send(sc, !mgmt, buf, R88EU_TXDESC + (int)len) ? -1 : 0;
}

/* rtwn_rxeof(): descriptor, PHY status, shift, the frame with its FCS; reports are skipped; 128-byte alignment */
const uint8_t* r88eu_rx_next(struct r88eu* d, const uint8_t* buf, int len, int* used, int* flen, int* rssi)
{
    struct rtwn_softc* sc = &d->sc;
    const struct r92c_rx_stat* stat = (const struct r92c_rx_stat*)buf;
    uint32_t rxdw0;
    int totlen, pktlen, infosz, shift;

    *used = len;
    *flen = 0;
    *rssi = 0;
    if (len < (int)sizeof(*stat))
        return NULL;
    rxdw0 = le32toh(stat->rxdw0);
    pktlen = MS(rxdw0, R92C_RXDW0_PKTLEN);
    if (pktlen == 0)
        return NULL;
    infosz = MS(rxdw0, R92C_RXDW0_INFOSZ) * 8;
    shift = MS(rxdw0, R92C_RXDW0_SHIFT);
    totlen = (int)sizeof(*stat) + infosz + shift + pktlen;
    if (totlen > len)
        return NULL;
    *used = roundup2(totlen, 128);
    if (MS(le32toh(stat->rxdw3), R88E_RXDW3_RPT) != R88E_RXDW3_RPT_RX)
        return NULL;
    if (rxdw0 & (R92C_RXDW0_CRCERR | R92C_RXDW0_ICVERR))
        return NULL;
    if (infosz >= 8 && (rxdw0 & R92C_RXDW0_PHYST)) {
        const uint8_t* physt = buf + sizeof(*stat);
        *rssi = ((physt[4] >> 1) & 0x7f) - 110;   /* r88e_get_rssi_ofdm() */
    }
    if (sc->rcr & R92C_RCR_APPFCS)
        pktlen -= 4;
    if (pktlen < 10)
        return NULL;
    *flen = pktlen;
    return buf + sizeof(*stat) + infosz + shift;
}

int r88eu_gone(const struct r88eu* d) { return d->gone; }

void r88eu_close(struct r88eu* d)
{
    if (!d)
        return;
    if ((d->sc.sc_flags & RTWN_STARTED) && !d->gone)
        rtwn_power_off(&d->sc);
    free(d->sc.sc_priv, M_RTWN_PRIV);
    if (g_dev == d)
        g_dev = NULL;
    free(d, M_RTWN_PRIV);
}
