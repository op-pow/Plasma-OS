/* PlasmaOS - the `gop` command: framebuffer modes and our desktop. */
#include "plasma.h"

static void wait_for_key(void)
{
    EFI_INPUT_KEY key;

    for (int i = 0; i < 18000; i++) {      /* ~3 minutes, 10 ms per poll */
        if (!EFI_ERROR(g.in->ReadKeyStroke(g.in, &key))) return;
        g.bs->Stall(10000);
    }
}

int cmd_gop(UINTN argc, CHAR16 **argv)
{
    UINT32 w = 0, h = 0;

    if (argc > 1 && wstrcmp(argv[1], U16("text")) == 0) {
        gfx_restore_mode();
        kprintf("restored the firmware text mode\n");
        return 0;
    }

    if (argc > 1 && wstrcmp(argv[1], U16("desktop")) == 0) {
        if (!gfx_init()) {
            con_set_color(EFI_LIGHTRED, EFI_BLACK);
            kprintf("no Graphics Output Protocol on this machine\n");
            con_reset_color();
            return 1;
        }
        if (!gfx_set_mode(1920, 1080)) {
            con_set_color(EFI_LIGHTRED, EFI_BLACK);
            kprintf("could not set a 1920x1080 (or larger) mode\n");
            con_reset_color();
            return 1;
        }

        {
            UINT32 fb_w = gfx.width, fb_h = gfx.height;
            UINT32 fb_stride = gfx.stride;
            UINT32 fb_mb = (UINT32)((gfx.stride * gfx.height * 4ULL) / (1024ULL * 1024ULL));

            gfx_desktop();
            wait_for_key();
            gfx_restore_mode();

            kprintf("desktop drawn at %llux%llu, now back in text mode\n",
                    (UINT64)fb_w, (UINT64)fb_h);
            kprintf("framebuffer was %llu MB (%llu bytes per scanline)\n",
                    (UINT64)fb_mb, (UINT64)(fb_stride * 4ULL));
        }
        return 0;
    }

    if (argc > 1 && wstrcmp(argv[1], U16("list")) == 0) {
        gfx_list_modes();
        return 0;
    }

    if (argc > 1 && wstrcmp(argv[1], U16("bench")) == 0) {
        if (!gfx_set_mode(1920, 1080)) {
            con_set_color(EFI_LIGHTRED, EFI_BLACK);
            kprintf("could not set a 1920x1080 (or larger) mode\n");
            con_reset_color();
            return 1;
        }
        gfx_bench();
        return 0;
    }

    if (argc > 1) {
        const CHAR16 *p = argv[1];

        /* WxH */
        while (*p >= '0' && *p <= '9') { w = w * 10 + (UINT32)(*p - '0'); p++; }
        if (*p == 'x' || *p == 'X') {
            p++;
            while (*p >= '0' && *p <= '9') { h = h * 10 + (UINT32)(*p - '0'); p++; }
        }
        if (!w || !h) return cmd_usage("gop [list|WxH|desktop|text]");

        if (!gfx_set_mode(w, h)) {
            con_set_color(EFI_LIGHTRED, EFI_BLACK);
            kprintf("no mode matching %llux%llu\n", (UINT64)w, (UINT64)h);
            con_reset_color();
            return 1;
        }

        kprintf("mode set: %llux%llu, %s, scanline %llu px\n",
                (UINT64)gfx.width, (UINT64)gfx.height,
                gfx.bgr ? "BGRA8888" : "RGBA8888", (UINT64)gfx.stride);
        kprintf("framebuffer: %llu MB at %p\n",
                (UINT64)((gfx.stride * gfx.height * 4ULL) / (1024ULL * 1024ULL)),
                (void *)gfx.base);
        return 0;
    }

    gfx_list_modes();
    return 0;
}
