#include "cliutil.h"

static char up(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }

int cli_name_eq(const char *a, const char *b)
{
    for (; *a && *b && *a != ':' && *b != ':'; a++, b++)
        if (up(*a) != up(*b)) return 0;
    if (*a == ':' && !a[1]) a++;
    if (*b == ':' && !b[1]) b++;
    return *a == 0 && *b == 0;
}

int cli_name_ok(const char *s)
{
    int n;
    for (n = 0; s[n]; n++) {
        unsigned char c = (unsigned char)s[n];
        if (c < 0x21 || c == 0x7F || c == ':' || c == '/') return 0;
    }
    return n >= 1 && n < RDB_NAME_LEN;
}

int cli_parse_int(const char *s, int32_t *out)
{
    uint32_t v = 0;
    int neg = 0, digits = 0;
    if (*s == '-' || *s == '+') neg = (*s++ == '-');
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
        uint32_t d = (uint32_t)(*s - '0');
        if (v > (0x80000000u - d) / 10u) return 0;     /* past -2147483648 */
        v = v * 10u + d; digits++;
    }
    if (!digits || (!neg && v > 0x7FFFFFFFu)) return 0;
    *out = neg ? (int32_t)(0u - v) : (int32_t)v;
    return 1;
}

int cli_parse_pair(const char *s, char *name, int namesz, int32_t *out)
{
    int eq = -1, i, n;
    for (i = 0; s[i]; i++) if (s[i] == '=') eq = i;
    if (eq <= 0) return 0;
    n = eq;
    if (s[n - 1] == ':') n--;
    if (n <= 0 || n >= namesz) return 0;
    for (i = 0; i < n; i++) name[i] = s[i];
    name[n] = 0;
    return cli_parse_int(s + eq + 1, out);
}

static int drv_eq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) if (up(*a) != up(*b)) return 0;
    return *a == 0 && *b == 0;
}

static int wanted_disk(const char *drv, uint32_t unit, const char *driver, int32_t want_unit)
{
    if (driver && !drv_eq(drv, driver)) return 0;
    if (want_unit >= 0 && unit != (uint32_t)want_unit) return 0;
    return 1;
}

int cli_pick(const char *want, const char *driver, int32_t unit,
             const MountedPart mounts[], int n_mounts,
             const CliCand cands[], int n_cands, int *pick, int *mount)
{
    int i, found = 0;
    if (mount) *mount = -1;
    for (i = 0; i < n_mounts; i++) {
        const MountedPart *m = &mounts[i];
        int k;
        if (!cli_name_eq(m->name, want) || !wanted_disk(m->driver, m->unit, driver, unit)) continue;
        if (mount) *mount = i;
        for (k = 0; k < n_cands; k++)
            if (drv_eq(cands[k].driver, m->driver) && cands[k].unit == m->unit &&
                cands[k].low_cyl == m->low_cyl && cands[k].high_cyl == m->high_cyl) {
                *pick = k;
                return CLI_FOUND;
            }
        return CLI_MOUNT_NOT_IN_TABLE;
    }
    for (i = 0; i < n_cands; i++) {
        if (!cli_name_eq(cands[i].name, want) ||
            !wanted_disk(cands[i].driver, cands[i].unit, driver, unit)) continue;
        if (found++) return CLI_AMBIGUOUS;
        *pick = i;
    }
    return found ? CLI_FOUND : CLI_NOT_FOUND;
}

int cli_parse_ksver(const char *s, int32_t *out)
{
    static const struct { const char *rel; int32_t ver; } k[] = {
        { "1.2", 33 }, { "1.3", 34 }, { "2.0", 36 }, { "2.04", 37 }, { "2.05", 37 }, { "2.1", 38 },
        { "3.0", 39 }, { "3.1", 40 }, { "3.1.4", 46 }, { "3.2", 47 }, { 0, 0 }
    };
    int i, dot = 0;
    for (i = 0; s[i]; i++) if (s[i] == '.') dot = 1;
    if (!dot) return cli_parse_int(s, out) && *out > 0 && *out < 256;
    for (i = 0; k[i].rel; i++) {
        const char *a = k[i].rel, *b = s;
        while (*a && *a == *b) { a++; b++; }
        if (!*a && !*b) { *out = k[i].ver; return 1; }
    }
    return 0;
}

int cli_parse_at(const char *s, char *name, int namesz, int32_t *ver)
{
    int at = -1, i, n;
    for (i = 0; s[i]; i++) if (s[i] == '@') at = i;
    if (at <= 0) return 0;
    n = at;
    if (s[n - 1] == ':') n--;
    if (n <= 0 || n >= namesz) return 0;
    for (i = 0; i < n; i++) name[i] = s[i];
    name[n] = 0;
    return cli_parse_ksver(s + at + 1, ver);
}

int cli_pick_version(const int32_t vers[], int n, int32_t running)
{
    int i, best = -1, tie = 0;
    for (i = 0; i < n; i++) {
        if (vers[i] > running) continue;
        if (best < 0 || vers[i] > vers[best]) { best = i; tie = 0; }
        else if (vers[i] == vers[best]) tie = 1;
    }
    if (best >= 0 && tie) return -2;
    return best;
}
