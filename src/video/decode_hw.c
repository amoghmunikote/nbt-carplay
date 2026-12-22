// nbt_decoder: the car's hardware decoder (--hw)
#include "decoder.h"

/* ---- the car's hardware decoder (--hw) ---- */

/* decoding by the car does not work out after all: note it for native_service (no --hw for the next sessions) and
 * end, the session ends with us (switching to the CPU in the middle of a stream would need a new car stream) */
static void hw_give_up(const char* why)
{
    say("hw: %s, giving up: decoder.hwfail written, the next session decodes on the CPU", why);
    const int fd = open("decoder.hwfail", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        if (write(fd, why, strlen(why)) < 0) {
        }
        close(fd);
    }
    car_close();
    _exit(3);
}

/* a reference picture's row in the reference table: its handle, once the car has a surface for it */
static int hw_row(VdpVideoSurface handle)
{
    return handle >= 1 && handle <= HW_HANDLES && g_hw.surf[handle] ? (int)handle : -1;
}

/* a picture the car did not decode; gives up when it never worked or keeps failing */
static VdpStatus hw_failed(VdpStatus status)
{
    ++g_hw.errors;
    ++g_hw.in_a_row;
    if (g_hw.in_a_row >= HW_GIVE_UP && !g_hw.pictures)
        hw_give_up("VideoDecode never worked");
    if (g_hw.in_a_row >= 10 * HW_GIVE_UP)
        hw_give_up("VideoDecode keeps failing");
    return status;
}

/* FFmpeg's VDPAU render call: one picture (its slices, each after 00 00 01) into the surface of handle target */
VdpStatus hw_render(VdpDecoder decoder, VdpVideoSurface target, VdpPictureInfo const* info, uint32_t count,
                           VdpBitstreamBuffer const* buffers)
{
    (void)decoder;
    const VdpPictureInfoH264* pic = (const VdpPictureInfoH264*)info;
    static struct { const void* data; uint32_t size; } list[512];
    static int said_scaling;
    if (target < 1 || target > HW_HANDLES || count > 512)
        return VDP_STATUS_INVALID_HANDLE;
    if (!hw_flat_scaling(pic)) {
        if (!said_scaling)
            say("hw: the stream uses its own scaling matrices, which this hand-over does not carry");
        said_scaling = 1;
        hw_give_up("own scaling matrices");
    }
    if (hw_bsp_fill(g_hw.bsp, pic, hw_row) < 0) {
        if (g_hw.in_a_row < 3 || g_hw.in_a_row % 50 == 0)
            say("hw: a reference picture without a surface (picture %lu)", g_hw.pictures);
        return hw_failed(VDP_STATUS_INVALID_HANDLE);
    }
    for (uint32_t i = 0; i < count; ++i) {
        list[i].data = buffers[i].bitstream;
        list[i].size = buffers[i].bitstream_bytes;
    }
    for (int i = 0; i <= HW_HANDLES; ++i) {
        g_hw.table[2 * i] = g_hw.surf[i];
        g_hw.table[2 * i + 1] = 0;
    }
    void* surface = g_hw.surf[target] ? g_hw.surf[target] : (void*)-1;
    g_hw.pts += 1000000 / g_opt.fps;
    const long long t0 = now_us();
    const int r = ((nv_decode_fn)nv_method(g_car.nv, NV_DECODE))(g_car.nv, g_car.stream, list, count, g_hw.pts, 0,
                                                                g_hw.bsp, g_hw.table, HW_HANDLES + 1, &surface);
    const long long dt = now_us() - t0;
    if (r < 0 || !surface || surface == (void*)-1) {
        if (g_hw.in_a_row < 3 || g_hw.in_a_row % 50 == 0)
            say("hw: VideoDecode failed 0x%08x after %lld ms (picture %lu, handle %u, %u buffers, %d slices)", r,
                dt / 1000, g_hw.pictures, (unsigned)target, (unsigned)count, (int)pic->slice_count);
        return hw_failed(VDP_STATUS_ERROR);
    }
    if (!g_hw.pictures || g_hw.reconf_first) {
        say("hw: first picture%s decoded by the car in %lld ms (surface %p, %d slices, frame_num %u, %s)",
            g_hw.reconf_first ? " after reconfigure" : "", dt / 1000, surface, (int)pic->slice_count,
            (unsigned)pic->frame_num, pic->is_reference ? "reference" : "not a reference");
        g_hw.reconf_first = 0;
    }
    if (!g_hw.surf[target])
        say("hw: handle %u = surface %p", (unsigned)target, surface);
    g_hw.surf[target] = surface;
    g_hw.in_a_row = 0;
    ++g_hw.pictures;
    return VDP_STATUS_OK;
}

static void hw_release(void* opaque, uint8_t* data)
{
    (void)data;
    g_hw.in_use[(intptr_t)opaque] = 0;
}

int hw_get_buffer(AVCodecContext* avctx, AVFrame* frame, int flags)
{
    if (frame->format != AV_PIX_FMT_VDPAU)
        return avcodec_default_get_buffer2(avctx, frame, flags);
    for (int h = 1; h <= HW_HANDLES; ++h) {
        if (g_hw.in_use[h])
            continue;
        frame->buf[0] = av_buffer_create(&g_hw.token[h], 1, hw_release, (void*)(intptr_t)h, 0);
        if (!frame->buf[0])
            return AVERROR(ENOMEM);
        g_hw.in_use[h] = 1;
        frame->data[3] = (uint8_t*)(intptr_t)h;
        return 0;
    }
    say("hw: all %d surfaces in use", HW_HANDLES);
    return AVERROR(ENOMEM);
}

static int car_reconfigure_hw(int w, int h, int pic_w, int pic_h)
{
    const int rows = shown_rows(pic_h);
    const struct rect source = {0, 0, (uint32_t)pic_w, (uint32_t)rows};
    const struct rect destination = {0, 0, (uint32_t)g_car.buf_w, (uint32_t)g_car.out_h};
    const struct conf_video conf = {(uint32_t)w, (uint32_t)h, 1.0f, (float)g_opt.fps, 0, DECODER_H264, 0, 0, 0,
                                    50000000u, 0, HW_HANDLES, STREAM_ID};
    void* nv = g_car.nv;
    uint32_t* const seq_slot = (uint32_t*)((uint8_t*)g_car.stream + CVIDEO_SEQ_AT);

    display_pause();
    for (int i = 0; i < 3; ++i) {
        if (g_box.pic[i].hw)
            av_frame_unref(g_box.pic[i].hw);
        g_box.pic[i].surface = 0;
    }
    memset(g_hw.surf, 0, sizeof(g_hw.surf));
    memset(g_hw.table, 0, sizeof(g_hw.table));
    g_hw.in_a_row = 0;
    {
        int busy = 0;
        for (int i = 1; i <= HW_HANDLES; ++i)
            busy += g_hw.in_use[i] != 0;
        if (busy)
            say("hw: note: %d handle(s) still marked in_use before reconfigure", busy);
    }

    panel_reset_for_reconfigure();

    const uint32_t saved_seq = *seq_slot;
    say("hw: reconfiguring stream %dx%d -> %dx%d (picture %dx%d, %d rows shown, buffers %dx%d, seq %u)", g_car.w,
        g_car.h, w, h, pic_w, pic_h, rows, g_car.buf_w, g_car.out_h, (unsigned)saved_seq);

    const int r = ((nv_configure_fn)nv_method(nv, NV_CONFIGURE))(nv, g_car.stream, &conf);
    *seq_slot = saved_seq;
    if (r < 0) {
        say("hw: VideoConfigure reconfigure %dx%d -> %dx%d failed 0x%08x", g_car.w, g_car.h, w, h, r);
        g_car.ready = 0;
        g_hw.active = 0;
        display_resume();
        return -1;
    }
    sub_mixer(w, h, g_car.buf_w, g_car.out_h);
    const int rs = ((nv_rect_fn)nv_method(nv, NV_SOURCE))(nv, g_car.stream, &source);
    const int rd = ((nv_rect_fn)nv_method(nv, NV_DEST))(nv, g_car.stream, &destination);
    g_car.w = w;
    g_car.h = h;
    panel_open();
    g_hw.reconf_first = 1;
    display_resume();
    say("hw: stream reconfigured to %dx%d (buffers %dx%d, src 0x%08x, dst 0x%08x, seq %u restored)", w, h, g_car.buf_w,
        g_car.out_h, rs, rd, (unsigned)*seq_slot);
    return 0;
}

/* FFmpeg asks for the output format once it knows the stream (SPS): the car decodes it if it takes the decoder */
enum AVPixelFormat hw_get_format(AVCodecContext* avctx, const enum AVPixelFormat* formats)
{
    const enum AVPixelFormat* f = formats;
    while (*f != AV_PIX_FMT_NONE && *f != AV_PIX_FMT_VDPAU)
        ++f;
    if (*f == AV_PIX_FMT_VDPAU && !g_hw.failed && !g_opt.bench) {
        const int w = avctx->coded_width, h = avctx->coded_height;
        if (g_car.ready && g_hw.active && (w != g_car.w || h != g_car.h)) {
            if (car_reconfigure_hw(w, h, avctx->width, avctx->height) != 0)
                return AV_PIX_FMT_NONE;
        }
        if (!g_car.ready) {
            const int rows = shown_rows(avctx->height);
            const struct rect source = {0, 0, (uint32_t)avctx->width, (uint32_t)rows};
            /* only some rows shown (--rows): buffers of just those rows, so they are copied 1:1 and the window shows
             * them 1:1; with buffers of the whole coded height they are scaled up into them and down again by the
             * window (--hw-scale, and the fallback if the car refuses the smaller buffers) */
            const int direct = rows < h && !g_opt.hwscale;
            const struct rect destination = {0, 0, (uint32_t)w, (uint32_t)(direct ? rows : h)};
            const struct rect whole = {0, 0, (uint32_t)w, (uint32_t)h};
            say("hw: stream %dx%d (picture %dx%d, %d rows shown), profile %d level %d: asking the car to decode it", w, h,
                avctx->width, avctx->height, rows, avctx->profile, avctx->level);
            int r = car_stream_with(w, h, DECODER_H264, HW_HANDLES, &source, &destination, direct ? rows : h);
            if (r != 0 && direct) {
                say("hw: the car refused %dx%d buffers, trying %dx%d (the rows scaled twice)", w, rows, w, h);
                r = car_stream_with(w, h, DECODER_H264, HW_HANDLES, &source, &whole, h);
            }
            if (r != 0) {
                say("hw: the car did not take the decoder, decoding on the CPU");
                g_hw.failed = 1;
                g_car.ready = 0;
            } else
                g_hw.active = 1;
        }
        if (g_hw.active)
            return AV_PIX_FMT_VDPAU;
    }
    while (*formats != AV_PIX_FMT_NONE && (av_pix_fmt_desc_get(*formats)->flags & AV_PIX_FMT_FLAG_HWACCEL))
        ++formats;
    return *formats;
}
