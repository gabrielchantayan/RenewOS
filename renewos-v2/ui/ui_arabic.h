/* Private to ui_font.c. Unicode Arabic presentation forms, in logical order. */
#ifndef RENEWOS_V2_UI_ARABIC_H
#define RENEWOS_V2_UI_ARABIC_H

static int arabic_mark(uint32_t cp) {
    return (cp >= 0x064b && cp <= 0x065f) || cp == 0x0670 ||
           (cp >= 0x0610 && cp <= 0x061a) || (cp >= 0x06d6 && cp <= 0x06dc) ||
           (cp >= 0x06df && cp <= 0x06e4) || (cp >= 0x06e7 && cp <= 0x06e8) ||
           (cp >= 0x06ea && cp <= 0x06ed);
}

/* Entries are isolated, final (+1), and, for dual joining letters, initial
 * (+2) and medial (+3). Alef maksura has its latter pair in a different block. */
typedef struct {
    uint16_t isolated;
    uint8_t dual;
} arabic_form_t;

static const arabic_form_t *arabic_form(uint32_t cp) {
    static const arabic_form_t forms[] = {
        [0x02] = {0xfe81,0}, [0x03] = {0xfe83,0}, [0x04] = {0xfe85,0},
        [0x05] = {0xfe87,0}, [0x06] = {0xfe89,1}, [0x07] = {0xfe8d,0},
        [0x08] = {0xfe8f,1}, [0x09] = {0xfe93,0}, [0x0a] = {0xfe95,1},
        [0x0b] = {0xfe99,1}, [0x0c] = {0xfe9d,1}, [0x0d] = {0xfea1,1},
        [0x0e] = {0xfea5,1}, [0x0f] = {0xfea9,0}, [0x10] = {0xfeab,0},
        [0x11] = {0xfead,0}, [0x12] = {0xfeaf,0}, [0x13] = {0xfeb1,1},
        [0x14] = {0xfeb5,1}, [0x15] = {0xfeb9,1}, [0x16] = {0xfebd,1},
        [0x17] = {0xfec1,1}, [0x18] = {0xfec5,1}, [0x19] = {0xfec9,1},
        [0x1a] = {0xfecd,1}, [0x21] = {0xfed1,1}, [0x22] = {0xfed5,1},
        [0x23] = {0xfed9,1}, [0x24] = {0xfedd,1}, [0x25] = {0xfee1,1},
        [0x26] = {0xfee5,1}, [0x27] = {0xfee9,1}, [0x28] = {0xfeed,0},
        [0x29] = {0xfeef,1}, [0x2a] = {0xfef1,1}, [0x51] = {0xfb50,0},
        [0x59] = {0xfb66,1}, [0x5a] = {0xfb5e,1}, [0x5b] = {0xfb52,1},
        [0x5e] = {0xfb56,1}, [0x5f] = {0xfb62,1}, [0x60] = {0xfb5a,1},
        [0x63] = {0xfb76,1}, [0x64] = {0xfb72,1}, [0x66] = {0xfb7a,1},
        [0x67] = {0xfb7e,1}, [0x68] = {0xfb88,0}, [0x6c] = {0xfb84,0},
        [0x6d] = {0xfb82,0}, [0x6e] = {0xfb86,0}, [0x71] = {0xfb8c,0},
        [0x78] = {0xfb8a,0}, [0x84] = {0xfb6a,1}, [0x86] = {0xfb6e,1},
        [0x89] = {0xfb8e,1}, [0x8d] = {0xfbd3,1}, [0x8f] = {0xfb92,1},
        [0x91] = {0xfb9a,1}, [0x93] = {0xfb96,1}, [0x9a] = {0xfb9e,0},
        [0x9b] = {0xfba0,1}, [0x9e] = {0xfbaa,1}, [0xa0] = {0xfba4,0},
        [0xa1] = {0xfba6,1}, [0xa5] = {0xfbe0,0}, [0xa6] = {0xfbd9,0},
        [0xa7] = {0xfbd7,0}, [0xa8] = {0xfbdb,0}, [0xa9] = {0xfbe2,0},
        [0xab] = {0xfbde,0}, [0xac] = {0xfbfc,1}, [0xb0] = {0xfbe4,1},
        [0xb2] = {0xfbae,0}, [0xb3] = {0xfbb0,0}
    };
    if (cp < 0x620 || cp > 0x6d3) return NULL;
    const arabic_form_t *f = &forms[cp - 0x620];
    return f->isolated ? f : NULL;
}

static uint32_t lam_alef(uint32_t alef) {
    switch (alef) {
        case 0x0622: return 0xfef5;
        case 0x0623: return 0xfef7;
        case 0x0625: return 0xfef9;
        case 0x0627: return 0xfefb;
        default: return 0;
    }
}

/* Marks belong to their base, even when they occur inside a lam-alef. */
static uint32_t shape_arabic(uint32_t cp, const char **p, int joined, uint8_t *flags) {
    const char *next = *p;
    uint32_t following = utf8_next(&next);
    uint32_t ligature = 0;
    for (;;) {
        if (arabic_mark(following)) {
            *flags |= HAS_MARKS;
        } else if (cp != 0x644 || ligature || !(ligature = lam_alef(following))) {
            break;
        }
        *p = next;
        following = utf8_next(&next);
    }
    if (ligature) return ligature + joined;
    const arabic_form_t *f = arabic_form(cp);
    if (cp == 0x640 || cp == 0x200d) {
        *flags |= JOINS_NEXT;
        return cp;
    }
    if (!f) return cp == 0x621 ? 0xfe80 : cp;
    if (f->dual && (following == 0x640 || following == 0x200d || arabic_form(following))) {
        *flags |= JOINS_NEXT;
        return (cp == 0x649 ? 0xfbe8 : f->isolated + 2) + joined;
    }
    return f->isolated + joined;
}

/* Disconnect the tail when a line break or ellipsis cuts through a word. */
static uint32_t terminal_form(uint32_t cp) {
    if (cp == 0x640 || cp == 0x200d) return cp;
    if (cp == 0xfbe8 || cp == 0xfbe9) return cp + (0xfeef - 0xfbe8);
    return cp - 2;
}

#endif /* RENEWOS_V2_UI_ARABIC_H */
