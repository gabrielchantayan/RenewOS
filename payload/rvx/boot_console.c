/* SPDX-License-Identifier: GPL-3.0-only */
#include "boot_console.h"
#include "internal.h"
#include "rv_debug.h"
#include "../osos.h"
#include "../renew_layout.h"
#include "../../rvx-sdk/osos-2.0.5.h"
#include <stddef.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))
#define LCD_BASE      0x38300000u
#define LCD_CONFIG    REG32(LCD_BASE + 0x00u)
#define LCD_COMMAND   REG32(LCD_BASE + 0x04u)
#define LCD_DATA      REG32(LCD_BASE + 0x40u)

#define DISP_BASE     0x38900000u
#define DISP_CONTROL  REG32(DISP_BASE + 0x08u)
#define DISP_LAYERS   0x70u
#define DISP_SLOT0    0x58u
#define DISP_STEP     0x18u

#define BC_DRAM_BASE  0x08000000u
#define BC_DRAM_END   0x0c000000u

#define SCR_W         320u
#define SCR_H         240u
#define ROW_H         9u
#define MAX_ROWS      25u   /* rows 1..25 (y = 9..233), row 0 is header (y = 0..8) */
#define MAX_COLS      52u

#define COL_BG        0x0000u /* pure black */
#define COL_HDR_BG    0x0240u /* dark green */
#define COL_NEXT_BG   0x18e3u /* subtle dark gray cursor line */
#define COL_FG        0xffffu /* crisp white */
#define COL_ACCENT    0x07e0u /* bright green */
#define COL_DIM       0xad55u /* light gray timestamp */

/* 5x7 uppercase + digits + punctuation (MSB = left pixel). */
static const char alphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-+:./_=[]()<>#*";
static const uint8_t glyphs[][7] = {
    {14, 17, 19, 21, 25, 17, 14}, /* 0 */
    {4, 12, 4, 4, 4, 4, 14},      /* 1 */
    {14, 17, 1, 2, 4, 8, 31},     /* 2 */
    {30, 1, 1, 14, 1, 1, 30},     /* 3 */
    {2, 6, 10, 18, 31, 2, 2},     /* 4 */
    {31, 16, 16, 30, 1, 1, 30},   /* 5 */
    {14, 16, 16, 30, 17, 17, 14}, /* 6 */
    {31, 1, 2, 4, 8, 8, 8},       /* 7 */
    {14, 17, 17, 14, 17, 17, 14}, /* 8 */
    {14, 17, 17, 15, 1, 1, 14},   /* 9 */
    {14, 17, 17, 31, 17, 17, 17}, /* A */
    {30, 17, 17, 30, 17, 17, 30}, /* B */
    {14, 17, 16, 16, 16, 17, 14}, /* C */
    {30, 17, 17, 17, 17, 17, 30}, /* D */
    {31, 16, 16, 30, 16, 16, 31}, /* E */
    {31, 16, 16, 30, 16, 16, 16}, /* F */
    {14, 17, 16, 23, 17, 17, 15}, /* G */
    {17, 17, 17, 31, 17, 17, 17}, /* H */
    {14, 4, 4, 4, 4, 4, 14},      /* I */
    {7, 2, 2, 2, 2, 18, 12},      /* J */
    {17, 18, 20, 24, 20, 18, 17}, /* K */
    {16, 16, 16, 16, 16, 16, 31}, /* L */
    {17, 27, 21, 21, 17, 17, 17}, /* M */
    {17, 25, 21, 19, 17, 17, 17}, /* N */
    {14, 17, 17, 17, 17, 17, 14}, /* O */
    {30, 17, 17, 30, 16, 16, 16}, /* P */
    {14, 17, 17, 17, 21, 18, 13}, /* Q */
    {30, 17, 17, 30, 20, 18, 17}, /* R */
    {15, 16, 16, 14, 1, 1, 30},   /* S */
    {31, 4, 4, 4, 4, 4, 4},       /* T */
    {17, 17, 17, 17, 17, 17, 14}, /* U */
    {17, 17, 17, 17, 17, 10, 4},  /* V */
    {17, 17, 17, 21, 21, 21, 10}, /* W */
    {17, 17, 10, 4, 10, 17, 17},  /* X */
    {17, 17, 10, 4, 4, 4, 4},     /* Y */
    {31, 1, 2, 4, 8, 16, 31},     /* Z */
    {0, 0, 0, 31, 0, 0, 0},       /* - */
    {0, 4, 4, 31, 4, 4, 0},       /* + */
    {0, 4, 4, 0, 4, 4, 0},        /* : */
    {0, 0, 0, 0, 0, 6, 6},        /* . */
    {1, 2, 2, 4, 8, 8, 16},       /* / */
    {0, 0, 0, 0, 0, 0, 31},       /* _ */
    {0, 0, 31, 0, 31, 0, 0},      /* = */
    {14, 8, 8, 8, 8, 8, 14},      /* [ */
    {14, 2, 2, 2, 2, 2, 14},      /* ] */
    {2, 4, 8, 8, 8, 4, 2},        /* ( */
    {8, 4, 2, 2, 2, 4, 8},        /* ) */
    {2, 4, 8, 16, 8, 4, 2},       /* < */
    {8, 4, 2, 1, 2, 4, 8},        /* > */
    {10, 31, 10, 10, 31, 10, 0},  /* # */
    {0, 21, 14, 31, 14, 21, 0},   /* * */
};

static uint32_t t0_us;
static uint32_t line_seq;
static uint8_t started;
static volatile uint8_t finished;
static uint8_t flushing;
static volatile uint32_t busy;

/* 8 KiB in-RAM log transcript flushed to /RenewOS/boot_stage.txt at milestones. */
static struct rv_boot_transcript transcript;

const struct rv_boot_transcript *rv_debug_boot_log(void)
{
    return &transcript;
}

/* Single 320x9 RGB565 strip buffer (5,760 bytes in RVX trailer BSS). */
static uint16_t strip[SCR_W * ROW_H];

static int wait_bits(uintptr_t addr, uint32_t mask, uint32_t expected)
{
    for (unsigned rem = 200000u; rem; rem--)
        if ((REG32(addr) & mask) == expected)
            return 1;
    return 0;
}

static int lcd_cfg(uint32_t value)
{
    if (!wait_bits(LCD_BASE + 0x1cu, 2u, 2u))
        return 0;
    for (volatile unsigned d = 0; d < 200u; d++)
        ;
    LCD_CONFIG = value;
    return 1;
}

static int lcd_cmd(uint32_t value)
{
    if (!wait_bits(LCD_BASE + 0x1cu, 0x10u, 0u))
        return 0;
    LCD_COMMAND = value;
    return 1;
}

static int lcd_dat(uint32_t value)
{
    if (!wait_bits(LCD_BASE + 0x1cu, 0x10u, 0u))
        return 0;
    LCD_DATA = value;
    return 1;
}

static int lcd_reg(uint32_t cmd, uint32_t val)
{
    return lcd_cmd(cmd) && lcd_dat(val);
}

static int lcd_win(uint32_t cmd, unsigned start, unsigned end)
{
    return lcd_cmd(cmd) && lcd_dat(start >> 8) && lcd_dat(start & 255u) &&
           lcd_dat(end >> 8) && lcd_dat(end & 255u);
}

static void render_strip(const char *line, uint16_t bg, uint16_t fg, uint16_t bar_col)
{
    for (unsigned i = 0; i < SCR_W * ROW_H; i++)
        strip[i] = bg;
    if (bar_col != bg) {
        for (unsigned y = 0; y < ROW_H; y++) {
            strip[y * SCR_W + 0] = bar_col;
            strip[y * SCR_W + 1] = bar_col;
        }
    }
    unsigned x = 4u;
    for (unsigned col = 0; line[col] && col < MAX_COLS; col++, x += 6u) {
        char ch = line[col];
        if (ch >= 'a' && ch <= 'z')
            ch = (char)(ch - ('a' - 'A'));
        if (ch == ' ')
            continue;
        unsigned idx = 0;
        while (alphabet[idx] && alphabet[idx] != ch)
            idx++;
        if (!alphabet[idx])
            continue;
        uint16_t color = (col < 8 && bg == COL_BG) ? COL_DIM : fg;
        for (unsigned gy = 0; gy < 7u; gy++) {
            uint8_t bits = glyphs[idx][gy];
            uint16_t *dst = strip + (gy + 1u) * SCR_W + x;
            for (unsigned gx = 0; gx < 5u; gx++) {
                if (bits & (16u >> gx))
                    dst[gx] = color;
            }
        }
    }
}

static void blit_strip_lcd(unsigned y0)
{
    if ((REG32(LCD_BASE + 0x8cu) & 3u) != 0u)
        return; /* Frame engine busy; never fight active DMA */
    REG32(0x3c500048u) &= ~(1u << 1);  /* LCD clock */
    REG32(0x3c50004cu) &= ~(1u << 12); /* GPIO clock */
    uint32_t saved_cfg = LCD_CONFIG;
    uint32_t timing = saved_cfg & 0x80000007u;
    unsigned panel = (REG32(0x3cf000c4u) >> 4) & 3u;
    unsigned y1 = y0 + ROW_H - 1u;

    if (!lcd_cfg(timing | (panel < 2u ? 0xc20u : 0xda8u)))
        goto restore;
    if (panel < 2u) {
        if (!lcd_win(0x2au, 0u, SCR_W - 1u) || !lcd_win(0x2bu, y0, y1) || !lcd_cmd(0x2cu))
            goto restore;
    } else {
        if (!lcd_reg(0x210u, 0u) || !lcd_reg(0x211u, SCR_W - 1u) ||
            !lcd_reg(0x212u, y0) || !lcd_reg(0x213u, y1) ||
            !lcd_reg(0x200u, 0u) || !lcd_reg(0x201u, y0) || !lcd_cmd(0x202u))
            goto restore;
    }
    if (!lcd_cfg(timing | 0x100db0u))
        goto restore;
    for (unsigned i = 0; i < SCR_W * ROW_H; i++) {
        if (!lcd_dat(strip[i]))
            break;
    }
    wait_bits(LCD_BASE + 0x1cu, 2u, 2u);
restore:
    lcd_cfg(saved_cfg);
}

static uint32_t rgb565_to_argb8888(uint16_t p)
{
    uint32_t r = ((p >> 11) & 0x1fu) * 255u / 31u;
    uint32_t g = ((p >> 5) & 0x3fu) * 255u / 63u;
    uint32_t b = (p & 0x1fu) * 255u / 31u;
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

static void blit_strip_dram(unsigned y0, uint32_t disp)
{
    for (int k = 2; k >= 0; k--) {
        if (!(disp & (0x40u >> (unsigned)k)))
            continue;
        uintptr_t slot = DISP_BASE + DISP_SLOT0 + (unsigned)k * DISP_STEP;
        uint32_t stride = REG32(slot + 0x00u);
        uint32_t fmt = (REG32(slot + 0x04u) >> 8) & 0xffu;
        uint32_t src = REG32(slot + 0x08u);
        uint32_t size = REG32(slot + 0x0cu);
        uint32_t pos = REG32(slot + 0x14u);
        unsigned bpp = (fmt >= 2u && fmt <= 5u) ? 2u : (fmt == 6u || fmt == 7u) ? 4u : 0u;
        int16_t w = (int16_t)(size >> 16);
        int16_t h = (int16_t)(size & 0xffffu);
        int16_t lx = (int16_t)(pos >> 16);
        int16_t ly = (int16_t)(pos & 0xffffu);
        if (!bpp || stride < SCR_W * bpp || w < (int16_t)SCR_W || h < (int16_t)SCR_H ||
            lx != 0 || ly != 0)
            continue;
        if (src < BC_DRAM_BASE || src + stride * SCR_H > BC_DRAM_END)
            continue;
        uint8_t *base = (uint8_t *)(uintptr_t)src + (uintptr_t)y0 * stride;
        for (unsigned dy = 0; dy < ROW_H; dy++) {
            const uint16_t *srow = strip + dy * SCR_W;
            uint8_t *drow = base + dy * stride;
            if (bpp == 2u) {
                uint16_t *d16 = (uint16_t *)drow;
                for (unsigned x = 0; x < SCR_W; x++)
                    d16[x] = srow[x];
            } else {
                uint32_t *d32 = (uint32_t *)drow;
                for (unsigned x = 0; x < SCR_W; x++)
                    d32[x] = rgb565_to_argb8888(srow[x]);
            }
        }
        cfw_rvx_sync(base, base + ROW_H * stride);
        return;
    }
}

static void push_strip(unsigned y0)
{
    /* A handoff may have occurred while this strip was being rendered. */
    if (finished)
        return;
    uint32_t disp = DISP_CONTROL;
    if ((disp & DISP_LAYERS) == 0u)
        blit_strip_lcd(y0);
    else
        blit_strip_dram(y0, disp);
}

static void append_ram(const char *line)
{
    uint32_t used = transcript.used;
    if (used == UINT32_MAX)
        return;
    while (*line && used < sizeof transcript.text)
        transcript.text[used++] = *line++;
    if (used == sizeof transcript.text) {
        transcript.used = UINT32_MAX;
        return;
    }
    transcript.text[used++] = '\n';
    /* A USB request can interrupt a writer. Publish complete lines only. */
    __asm__ volatile("" ::: "memory");
    transcript.used = used;
}

static char *put_u32_dec(char *out, char *end, uint32_t v)
{
    char tmp[10];
    unsigned n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v);
    while (n && out < end)
        *out++ = tmp[--n];
    return out;
}

static char *put_str(char *out, char *end, const char *s)
{
    while (s && *s && out < end)
        *out++ = *s++;
    return out;
}

static void emit_line(const char *body)
{
    uint32_t irq = cfw_rvx_lock();
    if (busy) {
        cfw_rvx_unlock(irq);
        return;
    }
    busy = 1u;
    uint32_t now = NATIVE_CALL(Clock_GetMicroseconds)();
    if (!started) {
        started = 1u;
        t0_us = now;
    }
    uint32_t dt_ms = (now - t0_us) / 1000u;
    uint32_t sec = dt_ms / 1000u;
    uint32_t cs = (dt_ms % 1000u) / 10u;
    uint32_t seq = line_seq++;
    uint8_t draw = !finished;
    cfw_rvx_unlock(irq);

    char line[64];
    char *p = line;
    char *end = line + sizeof line - 1u;
    *p++ = '[';
    if (sec < 10u)
        *p++ = '0';
    p = put_u32_dec(p, end, sec);
    *p++ = '.';
    *p++ = (char)('0' + (cs / 10u) % 10u);
    *p++ = (char)('0' + cs % 10u);
    *p++ = ']';
    *p++ = ' ';
    p = put_str(p, end, body);
    *p = '\0';

    append_ram(line);

    if (draw) {
        if (seq == 0u) {
            render_strip("RENEWOS BOOT  PREV=SAFE  PREV+CENTER=RECOVERY",
                         COL_HDR_BG, COL_FG, COL_ACCENT);
            push_strip(0u);
        }
        unsigned slot = seq % MAX_ROWS;
        unsigned y0 = (1u + slot) * ROW_H;
        render_strip(line, COL_BG, COL_FG, COL_ACCENT);
        push_strip(y0);

        /* Highlight the next row as a clear separator cursor when wrapping. */
        unsigned next_slot = (slot + 1u) % MAX_ROWS;
        render_strip("--- NEXT ---", COL_NEXT_BG, COL_DIM, COL_NEXT_BG);
        push_strip((1u + next_slot) * ROW_H);
    }

    irq = cfw_rvx_lock();
    busy = 0u;
    cfw_rvx_unlock(irq);
}

void rvx_boot_log(const char *msg)
{
    emit_line(msg ? msg : "");
}

void rvx_boot_log_u32(const char *prefix, uint32_t value)
{
    char buf[56];
    char *p = buf;
    char *end = buf + sizeof buf - 1u;
    p = put_str(p, end, prefix);
    if (p < end)
        *p++ = ' ';
    p = put_u32_dec(p, end, value);
    *p = '\0';
    emit_line(buf);
}

void rvx_boot_log_str(const char *prefix, const char *arg)
{
    char buf[56];
    char *p = buf;
    char *end = buf + sizeof buf - 1u;
    p = put_str(p, end, prefix);
    if (p < end)
        *p++ = ' ';
    p = put_str(p, end, arg ? arg : "(NULL)");
    *p = '\0';
    emit_line(buf);
}

void rvx_boot_log_pair(const char *prefix, uint32_t a, uint32_t b)
{
    char buf[56];
    char *p = buf;
    char *end = buf + sizeof buf - 1u;
    p = put_str(p, end, prefix);
    if (p < end)
        *p++ = ' ';
    p = put_u32_dec(p, end, a);
    if (p < end)
        *p++ = '/';
    p = put_u32_dec(p, end, b);
    *p = '\0';
    emit_line(buf);
}

static void write_snapshot(void)
{
    uint32_t used = transcript.used;
    if (!used || used == UINT32_MAX || flushing)
        return;
    flushing = 1u;
    struct osos_path path;
    osos_path_init(&path, RENEW_ROOT "/boot_stage.txt");
    /* Legacy write-open overwrites the prefix without truncating. Only
     * discard the previous boot once; later snapshots grow monotonically. */
    static uint8_t written;
    if (!written)
        osos_file_delete(&path);
    void *f = NULL;
    if (!osos_file_open(&path, 2, &f)) {
        uint32_t wrote = 0;
        if (!osos_file_write(f, transcript.text, used, &wrote) && wrote)
            written = 1;
        osos_file_close(f);
    }
    flushing = 0u;
}

void rvx_boot_log_flush(void)
{
    if (!finished)
        write_snapshot();
}

int rvx_boot_log_active(void)
{
    return !finished;
}

static char *put_u32_hex(char *out, char *end, uint32_t v)
{
    static const char hx[] = "0123456789ABCDEF";
    for (int shift = 28; shift >= 0 && out < end; shift -= 4)
        *out++ = hx[(v >> (unsigned)shift) & 0xfu];
    return out;
}

void rvx_boot_log_hook(const char *pkg_id, uint32_t site, int enter)
{
    if (finished)
        return;
    char buf[56];
    char *p = buf;
    char *end = buf + sizeof buf - 1u;
    p = put_str(p, end, enter ? "HK> " : "HK< ");
    p = put_str(p, end, pkg_id ? pkg_id : "?");
    if (p < end)
        *p++ = ' ';
    p = put_u32_hex(p, end, site);
    *p = '\0';
    emit_line(buf);
}

void rvx_boot_log_done(void)
{
    if (finished)
        return;
    finished = 1u;
    write_snapshot();
}
