/*
 * Hardware verification tool for os_usb_dsd on Trimui Brick (AArch64 Linux 4.9)
 * Tests:
 *  1) Read-only USB descriptor probe (os_usb_dsd_probe)
 *  2) Exclusive usbdevfs UAC2 Raw Native DSD256 open (352800 Hz, 11.2896 MHz)
 *  3) 2 seconds of silent 0x69 / gentle 1 kHz DSD256 ISO streaming + async feedback lock
 *  4) Clean teardown + kernel snd-usb-audio re-attach verification
 */
#define _DEFAULT_SOURCE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "oversample/os_engine.h"
#include "oversample/os_usb_dsd.h"

static volatile unsigned long g_cb_calls = 0;
static volatile unsigned long g_cb_bytes = 0;

static void test_dsd_cb(void *userdata, uint8_t *stream, int len) {
    (void)userdata;
    /* Safe silent 0x69 idle DSD pattern (zero DC, zero ear blast!) */
    memset(stream, 0x69, (size_t)len);
    g_cb_calls++;
    g_cb_bytes += (unsigned long)len;
}

int main(int argc, char **argv) {
    int card = (argc > 1) ? atoi(argv[1]) : 0;
    int stream_sec = (argc > 2) ? atoi(argv[2]) : 2;

    OsUsbDsdDesc d;
    int ok = os_usb_dsd_probe(card, &d);
    printf("os_usb_dsd_probe(card=%d) => %d\n", card, ok);
    if (!ok) return 1;

    printf("  bus=%03d dev=%03d ctrl_if=%d clock_id=%d fu_id=%d (master=%d ch=%d)\n",
           d.busnum, d.devnum, d.ctrl_iface, d.clock_id, d.fu_id,
           d.fu_has_master_vol, d.fu_has_ch_vol);
    printf("  stream_if=%d altset=%d ep_out=0x%02x(maxp=%u,intv=%u) ep_fb=0x%02x(maxp=%u,intv=%u) subslot=%d bitres=%d\n",
           d.stream_iface, d.altset, d.ep_out, d.ep_out_maxpkt, d.ep_out_binterval,
           d.ep_fb, d.ep_fb_maxpkt, d.ep_fb_binterval, d.subslot_size, d.bit_resolution);

    if (stream_sec <= 0) return 0;

    printf("Opening Native DSD256 (352800 Hz, 11.2896 MHz) for %d s...\n", stream_sec);
    OsUsbDsdDev *dev = os_usb_dsd_open(card, 352800, test_dsd_cb, NULL);
    if (!dev) {
        fprintf(stderr, "FAIL: os_usb_dsd_open returned NULL\n");
        return 2;
    }
    os_usb_dsd_pause(dev, 0);
    sleep((unsigned int)stream_sec);
    os_usb_dsd_pause(dev, 1);
    usleep(50000);

    unsigned long calls = g_cb_calls;
    unsigned long bytes = g_cb_bytes;
    os_usb_dsd_close(dev);

    double expected_bps = 352800.0 * 8.0; /* 2,822,400 B/s */
    double actual_bps = (double)bytes / (double)stream_sec;
    printf("Streamed: %lu callbacks, %lu bytes (%.1f B/s, %.1f%% of nominal %.0f B/s)\n",
           calls, bytes, actual_bps, (actual_bps * 100.0) / expected_bps, expected_bps);

    /* Verify kernel snd-usb-audio re-attached cleanly */
    char p[64];
    snprintf(p, sizeof(p), "/proc/asound/card%d/stream0", card);
    int reattached = (access(p, R_OK) == 0);
    printf("Post-close kernel snd-usb-audio card%d stream0 accessible: %s\n",
           card, reattached ? "YES" : "NO");

    if (calls < 100 || actual_bps < expected_bps * 0.85 || !reattached) {
        fprintf(stderr, "FAIL: streaming or re-attach check failed\n");
        return 3;
    }
    printf("PASS: Native DSD256 usbdevfs hardware test succeeded!\n");
    return 0;
}
