/*
 * miniboot_host.c -- the staged boot's plain-C parts on the host: the choice of a slot (miniboot/slot.c) and the UART service's frame parser
 * (miniboot/frame.c), and the platform window's layout (miniboot/window.h). Exit 0 when every case passes.
 *
 * The choice is checked over every combination of two slots' validity, bad and good bytes and try count, against the rules of docs/buffee/BOOT_STAGES.md; then
 * a run of boots that fail until the image runs out of tries. The parser is checked on frames among other bytes, frames that start inside a false start,
 * and a megabyte of random bytes with frames dropped into it: what it hands on must be exactly the stream without the frames.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "frame.h"
#include "slot.h"
#include "window.h"

static int failures;
#define CHECK(cond, ...)                                                                                                                                       \
    do {                                                                                                                                                       \
        if (!(cond)) {                                                                                                                                         \
            if (failures++ < 20) {                                                                                                                             \
                printf("FAIL  ");                                                                                                                              \
                printf(__VA_ARGS__);                                                                                                                           \
                printf("\n");                                                                                                                                  \
            }                                                                                                                                                  \
        }                                                                                                                                                      \
    } while (0)

/* ---- the choice ---- */

static int usable(const slot_view_t *s) {
    return s->valid && !s->bad && (s->good || s->tries < SLOT_TRIES);
}

static void choice_all(void) {
    slot_view_t s1, s2;
    long cases = 0;
    int f0 = failures;

    for (int a = 0; a < 32; a++)
        for (int b = 0; b < 32; b++) {
            s1.valid = a & 1, s1.bad = a >> 1 & 1, s1.good = a >> 2 & 1, s1.tries = a >> 3;
            s2.valid = b & 1, s2.bad = b >> 1 & 1, s2.good = b >> 2 & 1, s2.tries = b >> 3;
            slot_choice_t c = slot_choose(&s1, &s2);
            const slot_view_t *ch = c.slot == 1 ? &s1 : &s2;
            cases++;
            /* an invalid slot is never started; a valid image is never refused for a slot that holds none */
            CHECK(c.slot == 0 || ch->valid, "s1 %02X s2 %02X: started an invalid slot %d", a, b, c.slot);
            CHECK(c.slot != 0 || (!s1.valid && !s2.valid), "s1 %02X s2 %02X: started nothing with a valid image there", a, b);
            /* slot 2 first while it is usable; slot 1 next whatever its state */
            CHECK(!usable(&s2) || c.slot == 2, "s1 %02X s2 %02X: a usable slot 2 not started", a, b);
            CHECK(usable(&s2) || !s1.valid || c.slot == 1, "s1 %02X s2 %02X: slot 1 not started", a, b);
            /* a try is spent exactly when the started image is not good and has one left (not on the last-resort start of a used-up slot 2) */
            int want_try = c.slot && !ch->good && ch->tries < SLOT_TRIES && !(c.slot == 2 && !usable(&s2)) ? ch->tries : -1;
            CHECK(c.try_at == want_try, "s1 %02X s2 %02X: try byte %d, want %d", a, b, c.try_at, want_try);
            /* slot 2 is marked bad exactly when its tries ran out without a good mark */
            int want_bad = s2.valid && !s2.bad && !s2.good && s2.tries >= SLOT_TRIES;
            CHECK(c.bad2 == want_bad, "s1 %02X s2 %02X: bad2 %d, want %d", a, b, c.bad2, want_bad);
        }
    printf("%s  the choice over all %ld combinations of two slots\n", failures == f0 ? "ok  " : "FAIL", cases);
}

/* Boots that apply the choice to the header bytes, as a stage does: a new slot 2 that never proves itself is started three times, then marked bad, and slot 1
   runs from then on; one that proves itself on its second start stays in use. */
static void program(slot_hdr_t *h, const slot_choice_t *c) {
    if (c->try_at >= 0) h->tries[c->try_at] = 0;
}

static void choice_runs(void) {
    slot_hdr_t h1, h2;
    slot_view_t s1, s2;
    int seq[8], f0 = failures;

    memset(&h1, 0xFF, sizeof h1);
    memset(&h2, 0xFF, sizeof h2);
    h1.good = 0;
    for (int boot = 0; boot < 6; boot++) {
        slot_state(&h1, &s1);
        slot_state(&h2, &s2);
        s1.valid = s2.valid = 1;
        slot_choice_t c = slot_choose(&s1, &s2);
        if (c.bad2) h2.bad = 0;
        program(c.slot == 1 ? &h1 : &h2, &c);
        seq[boot] = c.slot; /* and the image fails: no good mark */
    }
    CHECK(seq[0] == 2 && seq[1] == 2 && seq[2] == 2 && seq[3] == 1 && seq[4] == 1 && seq[5] == 1, "a failing slot 2: %d %d %d %d %d %d", seq[0], seq[1],
          seq[2], seq[3], seq[4], seq[5]);
    CHECK(h2.bad == 0 && h1.tries[0] == 0xFF, "a failing slot 2: bad %02X, slot 1's tries touched", h2.bad);

    memset(&h2, 0xFF, sizeof h2);
    for (int boot = 0; boot < 4; boot++) {
        slot_state(&h1, &s1);
        slot_state(&h2, &s2);
        s1.valid = s2.valid = 1;
        slot_choice_t c = slot_choose(&s1, &s2);
        program(c.slot == 1 ? &h1 : &h2, &c);
        seq[boot] = c.slot;
        if (boot == 1) h2.good = 0; /* the second start proves it */
    }
    CHECK(seq[0] == 2 && seq[1] == 2 && seq[2] == 2 && seq[3] == 2 && h2.tries[2] == 0xFF && h2.bad == 0xFF, "a slot 2 good on its second start: %d %d %d %d",
          seq[0], seq[1], seq[2], seq[3]);
    printf("%s  runs of boots: a slot 2 that fails three times, one that proves itself\n", failures == f0 ? "ok  " : "FAIL");
}

/* ---- the frames ---- */

static uint8_t outbuf[1 << 21];
static size_t nout;
static void out(uint8_t b) {
    outbuf[nout++] = b;
}

static void feed_str(frame_t *f, const char *s, uint16_t *cmds, int *ncmd) {
    for (; *s; s++) {
        uint16_t c = frame_feed(f, (uint8_t)*s, out);
        if (c) cmds[(*ncmd)++] = c;
    }
}

static void frame_case(const char *what, const char *in, const char *want_out, const char *want_cmds) {
    frame_t f = {{0}, 0};
    uint16_t cmds[8];
    int ncmd = 0, ok;
    char got[64] = "";

    nout = 0;
    feed_str(&f, in, cmds, &ncmd);
    for (int i = 0; i < ncmd; i++) sprintf(got + strlen(got), "%c%c ", cmds[i] >> 8, cmds[i] & 0xFF);
    ok = nout == strlen(want_out) && !memcmp(outbuf, want_out, nout) && !strcmp(got, want_cmds);
    CHECK(ok, "%s: handed on \"%.*s\", commands \"%s\"", what, (int)nout, outbuf, got);
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
}

static void frame_random(void) {
    static uint8_t in[1 << 20], want[1 << 21];
    static const char *cmds[] = {"ST", "RS", "P1", "P2", "U1", "U2", "BX", "XX"};
    frame_t f = {{0}, 0};
    size_t nwant = 0, nframes = 0, ngot = 0, i;
    uint16_t wantc[512], gotc[512];

    srand(12345);
    for (i = 0; i < sizeof in; i++) in[i] = (uint8_t)rand();
    nout = 0;
    for (i = 0; i < sizeof in; i++) {
        if (rand() % 4096 == 0 && nframes < 512) { /* a frame here, sometimes after part of the key */
            const char *c = cmds[rand() % 8];
            char fr[16];
            int part = rand() % 5;
            for (int k = 0; k < part; k++) {
                uint8_t b = (uint8_t)FRAME_KEY[k];
                want[nwant++] = b;
                uint16_t g = frame_feed(&f, b, out);
                if (g) gotc[ngot++] = g;
            }
            sprintf(fr, "%s[%s]", FRAME_KEY, c);
            for (int k = 0; k < FRAME_LEN; k++) {
                uint16_t g = frame_feed(&f, (uint8_t)fr[k], out);
                if (g) gotc[ngot++] = g;
            }
            wantc[nframes++] = FRAME_CMD(c[0], c[1]);
        }
        want[nwant++] = in[i];
        uint16_t g = frame_feed(&f, in[i], out);
        if (g) gotc[ngot++] = g;
    }
    for (i = 0; i < f.n; i++) out(f.held[i]); /* the bytes still held at the end */
    int ok = nout == nwant && !memcmp(outbuf, want, nwant) && ngot == nframes && !memcmp(gotc, wantc, nframes * sizeof *gotc);
    CHECK(ok, "random stream: %zu bytes handed on of %zu, %zu commands of %zu", nout, nwant, ngot, nframes);
    printf("%s  a megabyte of random bytes with %zu frames: every other byte handed on in order\n", ok ? "ok  " : "FAIL", nframes);
}

/* ---- the window: its ranges in order, page-aligned, apart, inside the megabyte; its table maps exactly them ---- */

static void window_layout(void) {
    struct { const char *name; uint32_t off, pa, n; int ram; } r[] = {
#define R_(name, off, pa, n, kind) {#name, off, pa, n, sizeof #kind == sizeof "RAM"},
        WINDOW_PAGES(R_)
#undef R_
    };
    unsigned nr = sizeof r / sizeof r[0], pages = 0;
    uint32_t l2[256], end = 0;

    CHECK((WINDOW_VA & 0xFFFFF) == 0 && WINDOW_VA >> 24 >= 0x1B && WINDOW_VA >> 24 <= 0x1F, "the window at %x: a megabyte among the platform's", WINDOW_VA);
    for (unsigned i = 0; i < nr; i++) {
        CHECK(r[i].off >= end, "%s at %x overlaps what comes before it (up to %x)", r[i].name, r[i].off, end);
        CHECK(!(r[i].off & 0xFFF) && !(r[i].pa & 0xFFF) && r[i].n, "%s: whole pages", r[i].name);
        end = r[i].off + (r[i].n << 12);
        CHECK(end <= WINDOW_SIZE, "%s ends at %x, outside the window", r[i].name, end);
        pages += r[i].n;
    }
    CHECK(r[0].ram && r[0].off == 0 && r[0].pa == 0x402F0000 && r[0].n == 32, "the on-chip RAM first, all 128 KB of it");
    CHECK(WINDOW_SRAM(0x4030C018u) == 0x1C018, "the bootloader's IRQ entry at window offset 0x1C018");
    window_l2(l2);
    unsigned mapped = 0;
    for (unsigned i = 0; i < nr; i++)
        for (uint32_t k = 0; k < r[i].n; k++) {
            uint32_t d = l2[(r[i].off >> 12) + k];
            CHECK((d & ~0xFFFu) == r[i].pa + (k << 12) && (d & 2), "%s page %u: descriptor %x", r[i].name, k, d);
            CHECK(r[i].ram ? !(d & 1) : (d & 1), "%s: %s", r[i].name, r[i].ram ? "executable" : "never executed");
        }
    for (unsigned i = 0; i < 256; i++) mapped += l2[i] != 0;
    CHECK(mapped == pages, "the table maps %u pages, the list has %u", mapped, pages);
    printf("%s  the window: %u ranges, %u of 256 pages, the last ending at %x\n", failures ? "FAIL" : "ok  ", nr, pages, end);
}

int main(void) {
    window_layout();
    choice_all();
    choice_runs();
    frame_case("a frame alone", "BUF![ST]", "", "ST ");
    frame_case("a frame among text", "abcBUF![RS]def", "abcdef", "RS ");
    frame_case("a false start, then a frame", "BUBUF![P1]", "BU", "P1 ");
    frame_case("a frame inside a broken one", "BUF![BUF![U2]", "BUF![", "U2 ");
    frame_case("a frame whose command is the key's first byte", "BUF![BU]x", "x", "BU ");
    frame_case("no closing bracket", "BUF![XX)", "BUF![XX)", "");
    frame_case("two frames back to back", "BUF![BX]BUF![BX]", "", "BX BX ");
    {   /* a block that ends in the key's first bytes: held, then handed on by the release, in order */
        frame_t f = {{0}, 0};
        const char *in = "dataBUF";
        nout = 0;
        for (const char *p = in; *p; p++) frame_feed(&f, (uint8_t)*p, out);
        size_t held = nout;
        frame_release(&f, out);
        int ok = held == 4 && nout == 7 && !memcmp(outbuf, in, 7) && f.n == 0;
        CHECK(ok, "release: %zu bytes before it, %zu after", held, nout);
        printf("%s  a block ending in the key's first bytes: held, then released in order\n", ok ? "ok  " : "FAIL");
    }
    frame_random();
    printf(failures ? "miniboot: %d check(s) FAILED\n" : "miniboot: all cases pass\n", failures);
    return failures != 0;
}
