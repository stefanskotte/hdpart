#include "presets.h"

const char *const kMaxTLabels[] = { "IDE safe", "SCSI", "No limit", "Custom", 0 };
const uint32_t    kMaxTValues[] = { 0x0001FE00u, 0x00FFFFFFu, 0x7FFFFFFFu };
const char *const kMaxTHelp[]   = {
    "Safe on every disk",
    "SCSI controllers",
    "3.1.4+ IDE, or drivers that split",
    "Too high can silently corrupt data"
};

const char *const kMaskLabels[] = { "Default", "Zorro II DMA", "No mask", "Long-aligned", "Custom", 0 };
const uint32_t    kMaskValues[] = { 0x7FFFFFFEu, 0x00FFFFFEu, 0xFFFFFFFFu, 0xFFFFFFFCu };
const char *const kMaskHelp[]   = {
    "IDE, A3000 and 32-bit DMA",
    "24-bit DMA: see Buffer memory too",
    "IDE and A3000 only",
    "Only if your controller asks for it",
    "Advanced - enter a hex value"
};

const char *const kBufLabels[] = { "Default", "Low memory", "More cache", "Custom", 0 };
const uint32_t    kBufValues[] = { 30u, 10u, 100u };
const char *const kBufHelp[]   = {
    "FFS ~17 KB; PFS3 uses 150, ~155 KB",
    "FFS ~6 KB; PFS3 ~11 KB; SFS uses 32",
    "FFS ~56 KB, PFS3 ~106, SFS ~54",
    "Type a number, 1 or more"
};

const char *const kMemLabels[] = { "Any", "Chip", "Custom", 0 };
const uint32_t    kMemValues[] = { 0u, 3u };
const char *const kMemHelp[]   = {
    "IDE and 32-bit DMA",
    "Zorro II DMA with RAM above 16 MB",
    "Advanced - enter a hex value"
};

static void table(int kind, const char *const **labels, const uint32_t **values, int *n)
{
    switch (kind) {
        case PRESET_MAXT: *labels = kMaxTLabels; *values = kMaxTValues; *n = N_MAXT; break;
        case PRESET_MASK: *labels = kMaskLabels; *values = kMaskValues; *n = N_MASK; break;
        case PRESET_BUF:  *labels = kBufLabels;  *values = kBufValues;  *n = N_BUF;  break;
        default:          *labels = kMemLabels;  *values = kMemValues;  *n = N_MEM;  break;
    }
}

static char up(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }

/* Label match: case-insensitive, '-' and '_' stand for a space. */
static int label_eq(const char *label, const char *s)
{
    for (; *label && *s; label++, s++) {
        char a = up(*label), b = up(*s);
        if (a == '-') a = ' ';
        if (b == '-' || b == '_') b = ' ';
        if (a != b) return 0;
    }
    return *label == 0 && *s == 0;
}

const char *presets_name(int kind, uint32_t v)
{
    const char *const *l; const uint32_t *vals; int n, i;
    table(kind, &l, &vals, &n);
    for (i = 0; i < n; i++) if (vals[i] == v) return l[i];
    return 0;
}

int presets_parse_number(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    int digits = 0;
    if (!s) return 0;
    if ((s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) || s[0] == '$') {
        s += (s[0] == '$') ? 1 : 2;
        for (; *s; s++) {
            char c = up(*s); int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return 0;
            if (++digits > 8) return 0;
            v = (v << 4) | (uint32_t)d;
        }
    } else {
        for (; *s; s++) {
            uint32_t d;
            if (*s < '0' || *s > '9') return 0;
            d = (uint32_t)(*s - '0');
            if (v > (0xFFFFFFFFu - d) / 10u) return 0;   /* over 32 bits */
            v = v * 10u + d; digits++;
        }
    }
    if (!digits) return 0;
    *out = v;
    return 1;
}

int presets_parse(int kind, const char *s, uint32_t *out)
{
    const char *const *l; const uint32_t *vals; int n, i;
    if (!s) return 0;
    if (presets_parse_number(s, out)) return 1;
    table(kind, &l, &vals, &n);
    for (i = 0; i < n; i++) if (label_eq(l[i], s)) { *out = vals[i]; return 1; }
    return 0;
}

static int hexdig(char c)
{
    c = up(c);
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int presets_parse_fs(const char *s, uint32_t *out)
{
    char w[24];
    int n = 0, i;
    if (!s) return 0;
    if (((s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) || s[0] == '$')) return presets_parse_number(s, out);
    for (i = 0; s[i]; i++) {
        char c = up(s[i]);
        if (c == '+' || c == '_' || c == ' ') c = '-';
        if (n >= (int)sizeof(w) - 1) return 0;
        w[n++] = c;
    }
    w[n] = 0;
    /* FFS / OFS with options */
    if (n >= 3 && (w[0] == 'F' || w[0] == 'O') && w[1] == 'F' && w[2] == 'S' && (n == 3 || w[3] == '-')) {
        uint32_t t = 0x444F5300u | (w[0] == 'F' ? 1u : 0u);
        i = 3;
        while (w[i] == '-') {
            int k = i + 1, e = k;
            while (w[e] && w[e] != '-') e++;
            if (e - k == 4 && w[k] == 'I' && w[k+1] == 'N' && w[k+2] == 'T' && w[k+3] == 'L') t |= 2u;
            else if (e - k == 2 && w[k] == 'D' && w[k+1] == 'C') t |= 4u;
            else return 0;
            i = e;
        }
        if (w[i]) return 0;
        if (t & 4u) t &= ~2u;     /* DOS\4/\5: DirCache, which is international anyway */
        *out = t;
        return 1;
    }
    /* XYZn or XYZ\n */
    {
        int d;
        const char *q = s;
        if (n == 4 || (n == 5 && q[3] == '\\')) {
            for (i = 0; i < 3; i++) if ((unsigned char)q[i] < 0x21 || (unsigned char)q[i] > 0x7E) return 0;
            d = hexdig(q[n - 1]);
            if (d < 0) return 0;
            *out = ((uint32_t)(unsigned char)up(q[0]) << 24) | ((uint32_t)(unsigned char)up(q[1]) << 16) |
                   ((uint32_t)(unsigned char)up(q[2]) << 8) | (uint32_t)d;
            return 1;
        }
    }
    return 0;
}

void presets_dostype_label(char *out, uint32_t t)
{
    static const char hx[] = "0123456789ABCDEF";
    unsigned char b0 = (unsigned char)(t >> 24), b1 = (unsigned char)(t >> 16),
                  b2 = (unsigned char)(t >> 8),  b3 = (unsigned char)t;
    int p = 0;
    if (b0 >= 0x20 && b0 < 0x7F && b1 >= 0x20 && b1 < 0x7F && b2 >= 0x20 && b2 < 0x7F) {
        out[p++] = (char)b0; out[p++] = (char)b1; out[p++] = (char)b2; out[p++] = '\\';
        if (b3 < 10) out[p++] = (char)('0' + b3);
        else { out[p++] = hx[(b3 >> 4) & 0xF]; out[p++] = hx[b3 & 0xF]; }
    } else {
        int i; out[p++] = '0'; out[p++] = 'x';
        for (i = 0; i < 8; i++) out[p++] = hx[(t >> ((7 - i) * 4)) & 0xF];
    }
    out[p] = 0;
}

int presets_is_rom_fs(uint32_t t)
{
    return (t & 0xFFFFFF00u) == 0x444F5300u && (t & 0xFFu) <= 7u;
}

static void cat(char *o, int *p, const char *s) { while (*s) o[(*p)++] = *s++; }

void presets_fs_label(char *out, uint32_t t)
{
    if (presets_is_rom_fs(t)) {
        int p = 0;
        cat(out, &p, (t & 1u) ? "FFS" : "OFS");
        if (t & 2u) cat(out, &p, " Intl");
        if (t & 4u) cat(out, &p, " DC");
        out[p] = 0;
    } else {
        presets_dostype_label(out, t);
    }
}

uint32_t presets_volume_type(const uint8_t *b)
{
    int i, same = 1;
    for (i = 1; i < 512 && same; i++) same = b[i] == b[0];
    if (same) return PRESETS_VOL_EMPTY;
    for (i = 0; i < 3; i++) if (b[i] < 0x21 || b[i] > 0x7E) return PRESETS_VOL_UNKNOWN;
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

int presets_type_mismatch(uint32_t table, uint32_t volume)
{
    if (volume == PRESETS_VOL_EMPTY || volume == PRESETS_VOL_UNKNOWN) return 0;
    if ((table & 0xFFFFFF00u) != (volume & 0xFFFFFF00u)) return 1;
    return presets_is_rom_fs(table) && table != volume;
}
