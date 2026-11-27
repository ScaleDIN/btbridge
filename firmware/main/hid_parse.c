#include "hid_parse.h"
#include <string.h>

#define PAGE_GD    0x01
#define PAGE_KBD   0x07
#define PAGE_LED   0x08
#define PAGE_BTN   0x09
#define PAGE_CONS  0x0C
#define U(page, id) (((uint32_t)(page) << 16) | (id))

#define F_CONST    0x01
#define F_VAR      0x02
#define F_REL      0x04

typedef struct {
    uint16_t page;
    int32_t  lmin, lmax_s;
    uint32_t lmax_u, rsize, rcount;
    uint8_t  rid;
} globals_t;

static hidp_report_t *report_slot(hidp_map_t *m, uint8_t id)
{
    for (int i = 0; i < m->n_reports; i++)
        if (m->reports[i].id == id) return &m->reports[i];
    if (m->n_reports >= HIDP_MAX_REPORTS) { m->truncated = true; return NULL; }
    hidp_report_t *r = &m->reports[m->n_reports++];
    r->id = id;
    return r;
}

bool hidp_parse(const uint8_t *desc, size_t len, hidp_map_t *m)
{
    memset(m, 0, sizeof *m);
    globals_t g = { 0 }, stack[4];
    int sp = 0;
    uint32_t usages[HIDP_MAX_USAGES];
    bool usage_ext[HIDP_MAX_USAGES];
    int nu = 0;
    uint32_t umin = 0, umax = 0;
    bool umin_ext = false, umax_ext = false, have_min = false, have_max = false;

    size_t i = 0;
    while (i < len) {
        uint8_t b = desc[i++];
        if (b == 0xFE) {                              // long item: skip
            if (i + 2 > len) return false;
            i += 2 + desc[i];
            continue;
        }
        uint8_t sz = b & 3;
        if (sz == 3) sz = 4;
        if (i + sz > len) return false;
        uint32_t u = 0;
        for (int k = 0; k < sz; k++) u |= (uint32_t)desc[i + k] << (8 * k);
        int32_t s = sz == 1 ? (int8_t)u : sz == 2 ? (int16_t)u : (int32_t)u;
        i += sz;
        uint8_t type = (b >> 2) & 3, tag = b >> 4;

        if (type == 0) {                              // ---- main item
            if (tag == 0x8 || tag == 0x9) {           // Input / Output (Feature reports live elsewhere)
                uint8_t t = tag == 0x8 ? HIDP_INPUT : HIDP_OUTPUT;
                hidp_report_t *r = report_slot(m, g.rid);
                uint32_t bits = g.rsize * g.rcount;
                if (r && bits) {
                    uint16_t *pos = t == HIDP_INPUT ? &r->in_bits : &r->out_bits;
                    if (!(u & F_CONST) && g.rsize <= 32) {
                        if (m->n_fields >= HIDP_MAX_FIELDS) {
                            m->truncated = true;
                        } else {
                            hidp_field_t *f = &m->fields[m->n_fields++];
                            memset(f, 0, sizeof *f);
                            f->report_id = g.rid;
                            f->type = t;
                            f->flags = (uint8_t)u;
                            f->size = (uint8_t)g.rsize;
                            f->count = g.rcount > 1024 ? 1024 : (uint16_t)g.rcount;
                            f->bit_off = *pos;
                            f->logical_min = g.lmin;
                            // Logical Maximum is unsigned when the minimum is non-negative (e.g. 0..255 as 0x26 FF 00
                            // or as the 1-byte 0x25 FF).
                            f->logical_max = (g.lmin >= 0 && g.lmax_s < g.lmin) ? (int32_t)g.lmax_u : g.lmax_s;
                            for (int k = 0; k < nu; k++)
                                f->usages[k] = usage_ext[k] ? usages[k] : U(g.page, usages[k] & 0xFFFF);
                            f->n_usages = (uint8_t)nu;
                            if (have_min) f->usage_min = umin_ext ? umin : U(g.page, umin & 0xFFFF);
                            if (have_max) f->usage_max = umax_ext ? umax : U(g.page, umax & 0xFFFF);
                            if (have_min && !have_max) f->usage_max = f->usage_min;
                        }
                    }
                    *pos += bits;
                }
            }
            nu = 0; have_min = have_max = false;      // locals reset after every main item
        } else if (type == 1) {                       // ---- global item
            switch (tag) {
            case 0x0: g.page = (uint16_t)u; break;
            case 0x1: g.lmin = s; break;
            case 0x2: g.lmax_s = s; g.lmax_u = u; break;
            case 0x7: g.rsize = u; break;
            case 0x8: g.rid = (uint8_t)u; break;
            case 0x9: g.rcount = u; break;
            case 0xA: if (sp < 4) stack[sp++] = g; break;
            case 0xB: if (sp > 0) g = stack[--sp]; break;
            default: break;                           // physical min/max, unit, exponent
            }
        } else if (type == 2) {                       // ---- local item
            switch (tag) {
            case 0x0:
                if (nu < HIDP_MAX_USAGES) { usages[nu] = u; usage_ext[nu] = sz == 4; nu++; }
                break;
            case 0x1: umin = u; umin_ext = sz == 4; have_min = true; break;
            case 0x2: umax = u; umax_ext = sz == 4; have_max = true; break;
            default: break;
            }
        }
    }
    return true;
}

// ---- decoding ------------------------------------------------------------------------------

static uint32_t get_bits(const uint8_t *d, size_t len, uint32_t off, uint8_t size, bool *ok)
{
    if (off + size > len * 8) { *ok = false; return 0; }
    uint32_t v = 0;
    for (uint8_t b = 0; b < size; b++, off++)
        if (d[off >> 3] & (1u << (off & 7))) v |= 1u << b;
    *ok = true;
    return v;
}

static int32_t field_value(const hidp_field_t *f, uint32_t raw)
{
    if (f->logical_min < 0 && f->size < 32 && (raw & (1u << (f->size - 1))))
        return (int32_t)(raw | ~((1u << f->size) - 1));   // sign-extend
    return (int32_t)raw;
}

// Usage of variable element i (last explicit usage repeats, ranges count up).
static uint32_t var_usage(const hidp_field_t *f, int i)
{
    if (f->n_usages) return f->usages[i < f->n_usages ? i : f->n_usages - 1];
    uint32_t u = f->usage_min + (uint32_t)i;
    return u > f->usage_max ? f->usage_max : u;
}

static uint16_t field_page(const hidp_field_t *f)
{
    return (uint16_t)((f->n_usages ? f->usages[0] : f->usage_min) >> 16);
}

static bool is_mouse_usage(uint32_t u, uint8_t flags)
{
    if (u >> 16 == PAGE_BTN) return true;
    if (u == U(PAGE_CONS, 0x238)) return true;                 // AC Pan (horizontal wheel)
    if (u == U(PAGE_GD, 0x38)) return true;                    // wheel
    if ((u == U(PAGE_GD, 0x30) || u == U(PAGE_GD, 0x31)) && (flags & F_REL)) return true;
    return false;
}

static void add_key(hidp_kbd_t *k, int *n, uint8_t id, bool *rollover)
{
    for (int i = 0; i < *n; i++) if (k->keys[i] == id) return;
    if (*n >= 6) { *rollover = true; return; }
    k->keys[(*n)++] = id;
}

// System control usages (Generic Desktop 0x81 Power Down, 0x82 Sleep, 0x83 Wake Up) -> 1..3.
static bool is_system_usage(uint32_t u) { return u >= U(PAGE_GD, 0x81) && u <= U(PAGE_GD, 0x83); }
// Consumer page except AC Pan, which belongs to the mouse (horizontal wheel).
static bool is_consumer_usage(uint32_t u) { return u >> 16 == PAGE_CONS && u != U(PAGE_CONS, 0x238); }

static bool array_covers(const hidp_field_t *f, bool (*pred)(uint32_t))
{
    if (f->n_usages) {
        for (int i = 0; i < f->n_usages; i++) if (pred(f->usages[i])) return true;
        return false;
    }
    if (pred(f->usage_min) || pred(f->usage_max)) return true;
    // range spanning the whole predicate (e.g. consumer 0x00..0x3FF, system 0x80..0x8F)
    return pred == is_system_usage ? (f->usage_min <= U(PAGE_GD, 0x81) && f->usage_max >= U(PAGE_GD, 0x83))
                                   : (f->usage_min >> 16 == PAGE_CONS && f->usage_max >> 16 == PAGE_CONS);
}

int hidp_decode(const hidp_map_t *m, uint8_t report_id, const uint8_t *data, size_t len,
                hidp_kbd_t *kbd, hidp_mouse_t *mouse)
{
    return hidp_decode_ex(m, report_id, data, len, kbd, mouse, NULL) & (HIDP_GOT_KBD | HIDP_GOT_MOUSE);
}

int hidp_decode_ex(const hidp_map_t *m, uint8_t report_id, const uint8_t *data, size_t len,
                   hidp_kbd_t *kbd, hidp_mouse_t *mouse, hidp_extra_t *extra)
{
    int got = 0, nkeys = 0;
    bool rollover = false, ok;
    hidp_kbd_t k = { 0 };
    hidp_mouse_t ms = { 0 };
    hidp_extra_t ex = { 0 };

    for (int fi = 0; fi < m->n_fields; fi++) {
        const hidp_field_t *f = &m->fields[fi];
        if (f->type != HIDP_INPUT || f->report_id != report_id) continue;

        if (f->flags & F_VAR) {
            for (int i = 0; i < f->count; i++) {
                uint32_t usage = var_usage(f, i);
                uint16_t page = usage >> 16, id = usage & 0xFFFF;
                bool is_kbd = page == PAGE_KBD, is_mouse = is_mouse_usage(usage, f->flags);
                bool is_cons = !is_mouse && is_consumer_usage(usage), is_sys = is_system_usage(usage);
                if (!is_kbd && !is_mouse && !is_cons && !is_sys) continue;
                int32_t v = field_value(f, get_bits(data, len, f->bit_off + (uint32_t)i * f->size, f->size, &ok));
                if (!ok) continue;
                if (is_cons) {                           // bitmap of media keys: first pressed one wins
                    got |= HIDP_GOT_CONSUMER;
                    if (v && !ex.consumer) ex.consumer = id;
                } else if (is_sys) {
                    got |= HIDP_GOT_SYSTEM;
                    if (v && !ex.system) ex.system = (uint8_t)(id - 0x80);
                } else if (is_kbd) {
                    got |= HIDP_GOT_KBD;
                    if (!v) continue;
                    if (id >= 0xE0 && id <= 0xE7) k.mods |= 1u << (id - 0xE0);
                    else if (id >= 0x04 && id <= 0xFF) add_key(&k, &nkeys, (uint8_t)id, &rollover);
                    else if (id >= 0x01 && id <= 0x03) rollover = true;
                } else {
                    got |= HIDP_GOT_MOUSE;
                    if (page == PAGE_BTN) { if (v && id >= 1 && id <= 8) ms.buttons |= 1u << (id - 1); }
                    else if (usage == U(PAGE_GD, 0x30)) ms.x += v;
                    else if (usage == U(PAGE_GD, 0x31)) ms.y += v;
                    else if (usage == U(PAGE_GD, 0x38)) ms.wheel += v;
                    else if (usage == U(PAGE_CONS, 0x238)) ms.pan += v;
                }
            }
        } else if (field_page(f) == PAGE_KBD) {          // key array: each element is an index into the usages
            got |= HIDP_GOT_KBD;
            for (int i = 0; i < f->count; i++) {
                int32_t v = field_value(f, get_bits(data, len, f->bit_off + (uint32_t)i * f->size, f->size, &ok));
                if (!ok || v < f->logical_min || v > f->logical_max) continue;   // out of range = empty slot
                uint32_t idx = (uint32_t)(v - f->logical_min);
                uint32_t usage = f->n_usages ? (idx < f->n_usages ? f->usages[idx] : 0) : f->usage_min + idx;
                if (usage >> 16 != PAGE_KBD) continue;
                uint16_t id = usage & 0xFFFF;
                if (id == 0) continue;
                if (id <= 0x03) rollover = true;
                else if (id >= 0xE0 && id <= 0xE7) k.mods |= 1u << (id - 0xE0);
                else if (id <= 0xFF) add_key(&k, &nkeys, (uint8_t)id, &rollover);
            }
        } else if (array_covers(f, is_consumer_usage) || array_covers(f, is_system_usage)) {
            // media-key / system-control array: each element holds a usage index (0 / out of range = none)
            bool cons = array_covers(f, is_consumer_usage);
            got |= cons ? HIDP_GOT_CONSUMER : HIDP_GOT_SYSTEM;
            for (int i = 0; i < f->count; i++) {
                int32_t v = field_value(f, get_bits(data, len, f->bit_off + (uint32_t)i * f->size, f->size, &ok));
                if (!ok || v < f->logical_min || v > f->logical_max) continue;
                uint32_t idx = (uint32_t)(v - f->logical_min);
                uint32_t usage = f->n_usages ? (idx < f->n_usages ? f->usages[idx] : 0) : f->usage_min + idx;
                if (cons && is_consumer_usage(usage) && (usage & 0xFFFF) && !ex.consumer) ex.consumer = usage & 0xFFFF;
                if (!cons && is_system_usage(usage) && !ex.system) ex.system = (uint8_t)((usage & 0xFFFF) - 0x80);
            }
        }
    }
    if (rollover) memset(k.keys, 0x01, sizeof k.keys);
    if ((got & HIDP_GOT_KBD) && kbd) *kbd = k;
    if ((got & HIDP_GOT_MOUSE) && mouse) *mouse = ms;
    if ((got & (HIDP_GOT_CONSUMER | HIDP_GOT_SYSTEM)) && extra) *extra = ex;
    return got;
}

size_t hidp_build_leds(const hidp_map_t *m, uint8_t leds, uint8_t *report_id, uint8_t *out, size_t out_max)
{
    int rid = -1;
    for (int fi = 0; fi < m->n_fields && rid < 0; fi++)
        if (m->fields[fi].type == HIDP_OUTPUT && field_page(&m->fields[fi]) == PAGE_LED) rid = m->fields[fi].report_id;
    if (rid < 0) return 0;

    size_t bytes = 0;
    for (int i = 0; i < m->n_reports; i++)
        if (m->reports[i].id == rid) bytes = (m->reports[i].out_bits + 7) / 8;
    if (!bytes || bytes > out_max) return 0;
    memset(out, 0, bytes);

    for (int fi = 0; fi < m->n_fields; fi++) {
        const hidp_field_t *f = &m->fields[fi];
        if (f->type != HIDP_OUTPUT || f->report_id != rid || !(f->flags & F_VAR)) continue;
        for (int i = 0; i < f->count; i++) {
            uint32_t usage = var_usage(f, i);
            uint16_t id = usage & 0xFFFF;
            if (usage >> 16 != PAGE_LED || id < 1 || id > 5 || !(leds & (1u << (id - 1)))) continue;
            uint32_t bit = f->bit_off + (uint32_t)i * f->size;   // write value 1 into the element
            if (bit / 8 < bytes) out[bit / 8] |= 1u << (bit & 7);
        }
    }
    *report_id = (uint8_t)rid;
    return bytes;
}

bool hidp_has_keyboard(const hidp_map_t *m)
{
    for (int fi = 0; fi < m->n_fields; fi++)
        if (m->fields[fi].type == HIDP_INPUT && field_page(&m->fields[fi]) == PAGE_KBD) return true;
    return false;
}

bool hidp_has_mouse(const hidp_map_t *m)
{
    for (int fi = 0; fi < m->n_fields; fi++) {
        const hidp_field_t *f = &m->fields[fi];
        if (f->type != HIDP_INPUT || !(f->flags & F_VAR)) continue;
        for (int i = 0; i < f->count; i++)
            if (var_usage(f, i) == U(PAGE_GD, 0x30) && (f->flags & F_REL)) return true;
    }
    return false;
}
