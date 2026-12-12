#include "msvc_compat.h"
/*
 * view_tree.c — In-memory view tree from Phoenix ops batches.
 *
 * Maintains a hash table of ViewNodes keyed by int32_t id.
 * Ops are walked via wire_walk_ops() and applied to the tree:
 *   CREATE(1): insert node with kind, props, children
 *   UPDATE(2): merge new props into existing node
 *   CHILDREN(3): replace children list
 *   DELETE(4): remove node and unlink from all parents
 *   ROOT(5): set root node id
 *   FOCUS(6): set focused node id
 *   REQUESTFRAME(8): signal frame request
 *   CHILDEDITS(10): splice children (keep/delete/insert)
 */
#include "view_tree.h"
#include "wire.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* Hash table size — must be power of 2 */
#define HT_SIZE 8192
#define HT_MASK (HT_SIZE - 1)

/* Slot states */
#define SLOT_EMPTY    0
#define SLOT_OCCUPIED 1
#define SLOT_DELETED  2

typedef struct {
    uint8_t   state;
    ViewNode  node;
} HtSlot;

static HtSlot  *s_slots;
static int32_t  s_root;
static int32_t  s_focused;
static int       s_node_count;
static int       s_frame_requested;
static int32_t   s_focus_request;
static uint32_t  s_rev;            /* source of gen / props_rev / children_rev */

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION s_lock;
static volatile LONG    s_lock_state;   /* 0 none, 1 being made, 2 ready */
static void lock_ready(void)
{
    if (s_lock_state == 2) return;
    if (InterlockedCompareExchange(&s_lock_state, 1, 0) == 0) {
        InitializeCriticalSectionEx(&s_lock, 0, 0);
        InterlockedExchange(&s_lock_state, 2);
    } else {
        while (s_lock_state != 2) { /* spin: the other thread is a few instructions away */ }
    }
}
void view_tree_lock(void)   { lock_ready(); EnterCriticalSection(&s_lock); }
void view_tree_unlock(void) { LeaveCriticalSection(&s_lock); }
#else
void view_tree_lock(void)   { }
void view_tree_unlock(void) { }
#endif

int32_t view_tree_take_focus_request(void)
{
    int32_t id;
    view_tree_lock();
    id = s_focus_request;
    s_focus_request = 0;
    view_tree_unlock();
    return id;
}

/* ---- Hash table ---- */

static uint32_t hash_id(int32_t id)
{
    uint32_t h = (uint32_t)id;
    h ^= h >> 16;
    h *= 0x45d9f3b;
    h ^= h >> 16;
    return h & HT_MASK;
}

static HtSlot *ht_find(int32_t id)
{
    uint32_t idx = hash_id(id);
    uint32_t i;
    for (i = 0; i < HT_SIZE; i++) {
        HtSlot *s = &s_slots[(idx + i) & HT_MASK];
        if (s->state == SLOT_EMPTY)
            return NULL;
        if (s->state == SLOT_OCCUPIED && s->node.id == id)
            return s;
    }
    return NULL;
}

static void arr_free(VtProp *p)
{
    int32_t ai;
    for (ai = 0; ai < p->v.arr.count; ai++)
        free(p->v.arr.strings[ai]);
    free(p->v.arr.strings);
    free(p->v.arr.words);
    for (ai = 0; ai < p->v.arr.nspans; ai++) {
        free(p->v.arr.spans[ai].text);
        free(p->v.arr.spans[ai].link);
    }
    free(p->v.arr.spans);
}

static void node_free_props(ViewNode *n)
{
    int32_t i;
    for (i = 0; i < n->prop_count; i++) {
        if (n->props[i].tag == WV_STR && n->props[i].v.str.data) {
            free(n->props[i].v.str.data);
        } else if (n->props[i].tag == WV_ARR) {
            arr_free(&n->props[i]);
        }
    }
    free(n->props);
    n->props = NULL;
    n->prop_count = 0;
    n->prop_cap = 0;
}

static void node_free(ViewNode *n)
{
    node_free_props(n);
    free(n->children);
    n->children = NULL;
    n->nchildren = 0;
    n->cap_children = 0;
    if (n->force_value.text) {
        free(n->force_value.text);
        n->force_value.text = NULL;
    }
    n->force_value.valid = 0;
}

static HtSlot *ht_insert(int32_t id)
{
    uint32_t idx = hash_id(id);
    uint32_t i;
    HtSlot *first_deleted = NULL;
    for (i = 0; i < HT_SIZE; i++) {
        HtSlot *s = &s_slots[(idx + i) & HT_MASK];
        if (s->state == SLOT_OCCUPIED && s->node.id == id) {
            node_free(&s->node);
            return s;
        }
        if (s->state == SLOT_DELETED && !first_deleted)
            first_deleted = s;
        if (s->state == SLOT_EMPTY) {
            HtSlot *target = first_deleted ? first_deleted : s;
            memset(&target->node, 0, sizeof(target->node));
            target->state = SLOT_OCCUPIED;
            target->node.id = id;
            s_node_count++;
            return target;
        }
    }
    if (first_deleted) {
        memset(&first_deleted->node, 0, sizeof(first_deleted->node));
        first_deleted->state = SLOT_OCCUPIED;
        first_deleted->node.id = id;
        s_node_count++;
        return first_deleted;
    }
    return NULL;
}

static void ht_remove(int32_t id)
{
    HtSlot *s = ht_find(id);
    if (!s)
        return;
    node_free(&s->node);
    s->state = SLOT_DELETED;
    s_node_count--;
}

/* ---- Prop deep copy ---- */

/* An array element as a 32-bit word.  The guest writes worklet words that
   do not fit an i32 as i64 (they are the bits of a u32) and floats as f64. */
static int32_t wv_word(const Wv *wv)
{
    switch (wv->tag) {
    case WV_BOOL: return wv->v.boolean ? 1 : 0;
    case WV_I32:  return wv->v.i32;
    case WV_I64:  return (int32_t)(uint32_t)wv->v.i64;
    case WV_F64: {
        float f = (float)wv->v.f64;
        int32_t w;
        memcpy(&w, &f, 4);
        return w;
    }
    default:      return 0;
    }
}

static char *wv_strdup(const Wv *v)
{
    char *s;
    if (!v || v->tag != WV_STR) return NULL;
    s = (char *)malloc((size_t)v->v.str.len + 1);
    if (!s) return NULL;
    memcpy(s, v->v.str.data, (size_t)v->v.str.len);
    s[v->v.str.len] = '\0';
    return s;
}

static int wv_truthy(const Wv *v)
{
    return v && ((v->tag == WV_BOOL && v->v.boolean) || (v->tag == WV_I32 && v->v.i32));
}

/* Span keys (guest_prop_names.inc). */
#define SK_BOLD       103
#define SK_CODE       128
#define SK_COLOR      129
#define SK_ITALIC     257
#define SK_STRIKE     487
#define SK_TEXT       499
#define SK_UNDERLINE  540
#define SK_WEIGHT     551
#define SK_LINK       598

static void span_from_wv(const Wv *o, VtSpan *sp)
{
    const Wv *v;
    sp->text = wv_strdup(wv_obj_get(o, SK_TEXT));
    sp->link = wv_strdup(wv_obj_get(o, SK_LINK));
    if (wv_truthy(wv_obj_get(o, SK_BOLD))) sp->flags |= VT_SPAN_BOLD;
    v = wv_obj_get(o, SK_WEIGHT);
    if (v && ((v->tag == WV_I32 && v->v.i32 >= 600) || (v->tag == WV_F64 && v->v.f64 >= 600)))
        sp->flags |= VT_SPAN_BOLD;
    if (wv_truthy(wv_obj_get(o, SK_ITALIC))) sp->flags |= VT_SPAN_ITALIC;
    if (wv_truthy(wv_obj_get(o, SK_UNDERLINE))) sp->flags |= VT_SPAN_UNDERLINE;
    if (wv_truthy(wv_obj_get(o, SK_STRIKE))) sp->flags |= VT_SPAN_STRIKE;
    if (wv_truthy(wv_obj_get(o, SK_CODE))) sp->flags |= VT_SPAN_CODE;
    v = wv_obj_get(o, SK_COLOR);
    if (v && (v->tag == WV_I64 || v->tag == WV_I32)) {
        sp->color = v->tag == WV_I64 ? (uint32_t)v->v.i64 : (uint32_t)v->v.i32;
        sp->flags |= VT_SPAN_HAS_COLOR;
    }
}

static VtProp prop_from_wv(uint16_t key, const Wv *wv)
{
    VtProp p;
    memset(&p, 0, sizeof(p));
    p.key = key;
    p.tag = (uint8_t)wv->tag;
    switch (wv->tag) {
    case WV_NULL:
        break;
    case WV_BOOL:
        p.v.boolean = wv->v.boolean;
        break;
    case WV_I32:
        p.v.i32 = wv->v.i32;
        break;
    case WV_I64:
        p.v.i64 = wv->v.i64;
        break;
    case WV_F64:
        p.v.f64 = wv->v.f64;
        break;
    case WV_STR: {
        int32_t len = wv->v.str.len;
        char *copy = (char *)malloc(len + 1);
        if (copy) {
            memcpy(copy, wv->v.str.data, len);
            copy[len] = '\0';
        }
        p.v.str.data = copy;
        p.v.str.len = len;
        break;
    }
    case WV_ARR: {
        int32_t count = wv->v.arr.n;
        int32_t si;
        char **strings = NULL;
        int32_t scount = 0;
        if (count > 0) {
            strings = (char **)calloc(count, sizeof(char *));
            if (strings) {
                for (si = 0; si < count; si++) {
                    const Wv *elem = &wv->v.arr.items[si];
                    if (elem->tag == WV_STR) {
                        int32_t slen = elem->v.str.len;
                        char *sc = (char *)malloc(slen + 1);
                        if (sc) {
                            memcpy(sc, elem->v.str.data, slen);
                            sc[slen] = '\0';
                        }
                        strings[scount++] = sc;
                    }
                    /* Skip non-string array elements */
                }
            }
        }
        p.v.arr.strings = strings;
        p.v.arr.count = scount;
        for (si = 0; si < count; si++) {
            const Wv *elem = &wv->v.arr.items[si];
            if (elem->tag != WV_OBJ) continue;
            if (!p.v.arr.spans) {
                p.v.arr.spans = (VtSpan *)calloc(count, sizeof(VtSpan));
                if (!p.v.arr.spans) break;
            }
            span_from_wv(elem, &p.v.arr.spans[p.v.arr.nspans++]);
        }
        if (count > 0) {
            p.v.arr.words = (int32_t *)malloc((size_t)count * sizeof(int32_t));
            if (p.v.arr.words) {
                for (si = 0; si < count; si++)
                    p.v.arr.words[si] = wv_word(&wv->v.arr.items[si]);
                p.v.arr.nwords = count;
            }
        }
        break;
    }
    case WV_RECT:
        p.v.rect[0] = wv->v.rect[0];
        p.v.rect[1] = wv->v.rect[1];
        p.v.rect[2] = wv->v.rect[2];
        p.v.rect[3] = wv->v.rect[3];
        break;
    default:
        break;
    }
    return p;
}

static void node_set_props(ViewNode *n, const Wv *props)
{
    int32_t i;
    if (!props || props->tag != WV_OBJ)
        return;
    node_free_props(n);
    if (props->v.obj.n == 0)
        return;
    n->prop_cap = props->v.obj.n;
    n->props = (VtProp *)calloc(n->prop_cap, sizeof(VtProp));
    if (!n->props)
        return;
    n->prop_count = props->v.obj.n;
    for (i = 0; i < props->v.obj.n; i++)
        n->props[i] = prop_from_wv(props->v.obj.keys[i], &props->v.obj.vals[i]);
}

static void node_merge_props(ViewNode *n, const Wv *props)
{
    int32_t i, j;
    if (!props || props->tag != WV_OBJ)
        return;
    for (i = 0; i < props->v.obj.n; i++) {
        uint16_t key = props->v.obj.keys[i];
        int found = 0;
        for (j = 0; j < n->prop_count; j++) {
            if (n->props[j].key == key) {
                if (n->props[j].tag == WV_STR && n->props[j].v.str.data) {
                    free(n->props[j].v.str.data);
                } else if (n->props[j].tag == WV_ARR) {
                    arr_free(&n->props[j]);
                }
                n->props[j] = prop_from_wv(key, &props->v.obj.vals[i]);
                found = 1;
                break;
            }
        }
        if (!found) {
            if (n->prop_count >= n->prop_cap) {
                int32_t new_cap = n->prop_cap ? n->prop_cap * 2 : 8;
                VtProp *new_props = (VtProp *)realloc(n->props, new_cap * sizeof(VtProp));
                if (!new_props)
                    continue;
                n->props = new_props;
                n->prop_cap = new_cap;
            }
            n->props[n->prop_count++] = prop_from_wv(key, &props->v.obj.vals[i]);
        }
    }
}

/* ---- ForceValue extraction ---- */

/*
 * Extract forceValue fields from props, if PROP_FORCE_VALUE is present.
 *
 * The forceValue is a WV_OBJ. We know key 499 = text, key 811 = eventCount.
 * For seq/start/end we don't know exact u16 keys, so identify by wire type:
 *   - i64 that isn't key 811 → seq
 *   - string at key 499 → text
 *   - i32 fields → start (first), end (second)
 *   - i64 at key 811 → event_count
 */
static void extract_force_value(ViewNode *n, const Wv *props)
{
    const Wv *fv_wv;
    int32_t i;
    int i32_idx;

    if (!props || props->tag != WV_OBJ)
        return;

    fv_wv = wv_obj_get(props, PROP_FORCE_VALUE);
    if (!fv_wv || fv_wv->tag != WV_OBJ)
        return;

    /* Free old text if any */
    if (n->force_value.text) {
        free(n->force_value.text);
        n->force_value.text = NULL;
    }

    /* Remember old seq for change detection */
    {
        int64_t old_seq = n->force_value.seq;
        int     had_valid = n->force_value.valid;

        /* Reset to defaults */
        n->force_value.seq = 0;
        n->force_value.text = NULL;
        n->force_value.start = 0;
        n->force_value.end = 0;
        n->force_value.event_count = 0;
        n->force_value.valid = 0;

        i32_idx = 0;

        for (i = 0; i < fv_wv->v.obj.n; i++) {
            uint16_t key = fv_wv->v.obj.keys[i];
            const Wv *val = &fv_wv->v.obj.vals[i];

            if (key == PROP_TEXT && val->tag == WV_STR) {
                /* text field */
                int32_t len = val->v.str.len;
                char *copy = (char *)malloc(len + 1);
                if (copy) {
                    memcpy(copy, val->v.str.data, len);
                    copy[len] = '\0';
                }
                n->force_value.text = copy;
            } else if (key == 811 && val->tag == WV_I64) {
                /* eventCount (key 811) */
                n->force_value.event_count = val->v.i64;
            } else if (val->tag == WV_I64) {
                /* i64 that isn't eventCount → seq */
                n->force_value.seq = val->v.i64;
            } else if (val->tag == WV_I32) {
                /* i32 fields → start (first), end (second) */
                if (i32_idx == 0)
                    n->force_value.start = val->v.i32;
                else
                    n->force_value.end = val->v.i32;
                i32_idx++;
            }
        }

        /* Mark valid only if seq changed (or first time) */
        if (!had_valid || n->force_value.seq != old_seq)
            n->force_value.valid = 1;
    }

    if (n->force_value.valid) {
        fprintf(stderr, "[view_tree] forceValue node=%d seq=%lld text=\"%.40s\" "
                "start=%d end=%d eventCount=%lld\n",
                (int)n->id,
                (long long)n->force_value.seq,
                n->force_value.text ? n->force_value.text : "(null)",
                (int)n->force_value.start,
                (int)n->force_value.end,
                (long long)n->force_value.event_count);
    }
}

/* ---- Children management ---- */

static void node_set_children(ViewNode *n, const int32_t *kids, int32_t nkids)
{
    free(n->children);
    n->children = NULL;
    n->nchildren = 0;
    n->cap_children = 0;
    if (nkids <= 0 || !kids)
        return;
    n->children = (int32_t *)malloc(nkids * sizeof(int32_t));
    if (!n->children)
        return;
    memcpy(n->children, kids, nkids * sizeof(int32_t));
    n->nchildren = nkids;
    n->cap_children = nkids;
}

static void node_apply_child_edits(ViewNode *n, const OpEdit *edits, int32_t nedits)
{
    int32_t *result;
    int32_t  rcount = 0;
    int32_t  rcap;
    int32_t  at = 0;
    int32_t  i;

    rcap = n->nchildren + 64;
    result = (int32_t *)malloc(rcap * sizeof(int32_t));
    if (!result)
        return;

    for (i = 0; i < nedits; i++) {
        int32_t keep = edits[i].keep;
        int32_t del  = edits[i].del;
        int32_t nins = edits[i].nins;

        if (keep < 0) keep = 0;
        if (del < 0)  del = 0;
        if (keep > n->nchildren - at)
            keep = n->nchildren - at;

        /* grow result if needed */
        while (rcount + keep + nins > rcap) {
            rcap *= 2;
            result = (int32_t *)realloc(result, rcap * sizeof(int32_t));
            if (!result)
                return;
        }

        /* copy kept children */
        if (keep > 0) {
            memcpy(result + rcount, n->children + at, keep * sizeof(int32_t));
            rcount += keep;
            at += keep;
        }

        /* skip deleted */
        if (del > n->nchildren - at)
            del = n->nchildren - at;
        at += del;

        /* insert new */
        if (nins > 0 && edits[i].ins) {
            memcpy(result + rcount, edits[i].ins, nins * sizeof(int32_t));
            rcount += nins;
        }
    }

    /* copy remaining children after all edits */
    if (at < n->nchildren) {
        int32_t remaining = n->nchildren - at;
        while (rcount + remaining > rcap) {
            rcap *= 2;
            result = (int32_t *)realloc(result, rcap * sizeof(int32_t));
            if (!result)
                return;
        }
        memcpy(result + rcount, n->children + at, remaining * sizeof(int32_t));
        rcount += remaining;
    }

    free(n->children);
    n->children = result;
    n->nchildren = rcount;
    n->cap_children = rcap;
}

/* ---- Detach: remove node and clean up references ---- */

static void detach_node(int32_t id)
{
    uint32_t i;
    ht_remove(id);
    /* Remove from all children lists (like phoenix-qt) */
    for (i = 0; i < HT_SIZE; i++) {
        HtSlot *s = &s_slots[i];
        int32_t j, w;
        if (s->state != SLOT_OCCUPIED)
            continue;
        w = 0;
        for (j = 0; j < s->node.nchildren; j++) {
            if (s->node.children[j] != id)
                s->node.children[w++] = s->node.children[j];
        }
        if (w != s->node.nchildren)
            s->node.children_rev = ++s_rev;
        s->node.nchildren = w;
    }
}

/* ---- Motion ----
 *
 * Slots are f32s the guest numbers itself.  A MOTION op is a run of
 * commands; the ones that move slots are
 *   SET     8  slot value
 *   SPRING  2  slot id kind target mass stiffness damping ...
 * and the others (gesture programs and their bindings) are skipped by
 * their lengths.  A spring jumps straight to its target for now.
 *
 * Worklets come in several kinds, told apart by their first word:
 *   WK_BIND    channels read slots directly
 *              [magic, count, (channel, argb, s0, s1, s2, s3) * count]
 *   WK_INTERP  channels follow one slot through a piecewise-linear map
 *              [magic, src, _, divisor, _ * 10, npoints, x * npoints,
 *               _, nout, (channel, npoints, y * npoints) * nout, ...]
 */

#define MC_SET     8
#define MC_SPRING  2
#define WK_BIND    (-1792780819)
#define WK_INTERP  1887472117

static float   *s_mslots;
static uint8_t *s_mset;
static int32_t  s_mcap;
static uint32_t s_motion_rev;

static float word_f(int32_t w)
{
    float f;
    memcpy(&f, &w, 4);
    return f;
}

static void slot_put(int32_t slot, int32_t bits)
{
    if (slot < 0 || slot >= (1 << 20))
        return;
    if (slot >= s_mcap) {
        int32_t cap = s_mcap ? s_mcap : 1024;
        float *ns;
        uint8_t *nm;
        while (cap <= slot) cap *= 2;
        ns = (float *)realloc(s_mslots, (size_t)cap * sizeof(float));
        if (!ns) return;
        s_mslots = ns;
        nm = (uint8_t *)realloc(s_mset, (size_t)cap);
        if (!nm) return;
        s_mset = nm;
        memset(s_mset + s_mcap, 0, (size_t)(cap - s_mcap));
        s_mcap = cap;
    }
    s_mslots[slot] = word_f(bits);
    s_mset[slot] = 1;
}

static int slot_get(int32_t slot, float *out)
{
    if (slot < 0 || slot >= s_mcap || !s_mset[slot])
        return 0;
    *out = s_mslots[slot];
    return 1;
}

static void motion_run(const int32_t *w, int32_t n)
{
    int32_t i = 0;
    int moved = 0;
    while (i < n) {
        switch (w[i]) {
        case MC_SET:
            if (i + 3 > n) goto done;
            slot_put(w[i + 1], w[i + 2]);
            moved = 1;
            i += 3;
            break;
        case MC_SPRING:
            if (i + 5 > n) goto done;
            if (w[i + 3] == 2) {                    /* this guest's layout */
                slot_put(w[i + 1], w[i + 4]);
                i += 12;
            } else if (w[i + 3] == 7 && w[i + 4] == 2 && i + 6 <= n) {
                slot_put(w[i + 1], w[i + 5]);       /* sunbird's */
                i += 13;
            } else {
                goto done;
            }
            moved = 1;
            break;
        case 9:  i += 2; break;
        case 21: i += 5; break;
        case 22:
            if (i + 4 > n || w[i + 3] < 0) goto done;
            i += 4 + w[i + 3];
            break;
        case 23: i += 2; break;
        default:
            goto done;
        }
    }
done:
    if (moved)
        s_motion_rev++;
}

static const VtProp *node_prop(const ViewNode *node, uint16_t key)
{
    int32_t i;
    for (i = 0; i < node->prop_count; i++)
        if (node->props[i].key == key)
            return &node->props[i];
    return NULL;
}

static uint32_t argb_lerp(uint32_t a, uint32_t b, float t)
{
    uint32_t out = 0;
    int sh;
    for (sh = 0; sh < 32; sh += 8) {
        float ca = (float)((a >> sh) & 0xff), cb = (float)((b >> sh) & 0xff);
        int c = (int)(ca + (cb - ca) * t + 0.5f);
        out |= (uint32_t)(c < 0 ? 0 : c > 255 ? 255 : c) << sh;
    }
    return out;
}

static uint8_t byte_of(float v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v + 0.5f);
}

static void motion_set(VtMotion *m, int32_t channel, float v)
{
    switch (channel) {
    case 1: m->tx = v; m->has |= VT_MOTION_TX; break;
    case 2: m->ty = v; m->has |= VT_MOTION_TY; break;
    case 3: m->scale = v; m->has |= VT_MOTION_SCALE; break;
    case 6: m->rotation = v; m->has |= VT_MOTION_ROT; break;
    case 7: m->alpha = v; m->has |= VT_MOTION_ALPHA; break;
    default: break;
    }
}

static void eval_bind(const int32_t *w, int32_t n, VtMotion *m)
{
    int32_t count = w[1], k;
    for (k = 0; k < count && 2 + 6 * (k + 1) <= n; k++) {
        const int32_t *e = w + 2 + 6 * k;
        float v[4];
        if (e[1]) {
            if (e[0] != 8) continue;
            if (!slot_get(e[2], &v[0]) || !slot_get(e[3], &v[1]) ||
                !slot_get(e[4], &v[2]) || !slot_get(e[5], &v[3]))
                continue;
            m->background = ((uint32_t)byte_of(v[0]) << 24) | ((uint32_t)byte_of(v[1]) << 16) |
                            ((uint32_t)byte_of(v[2]) << 8) | byte_of(v[3]);
            m->has |= VT_MOTION_BG;
        } else if (slot_get(e[2], &v[0])) {
            motion_set(m, e[0], v[0]);
        }
    }
}

static void eval_interp(const int32_t *w, int32_t n, VtMotion *m)
{
    float x, div;
    int32_t npts, p, nout, o, seg = 0;
    const int32_t *xs;
    float t = 0;
    if (n < 17 || !slot_get(w[1], &x))
        return;
    div = word_f(w[3]);
    if (div == div && div != 0)
        x /= div;
    npts = w[14];
    if (npts < 1 || 15 + npts + 2 > n)
        return;
    xs = w + 15;
    if (npts > 1) {
        if (x <= word_f(xs[0])) {
            seg = 0; t = 0;
        } else if (x >= word_f(xs[npts - 1])) {
            seg = npts - 2; t = 1;
        } else {
            for (seg = 0; seg < npts - 2 && x >= word_f(xs[seg + 1]); seg++)
                ;
            {
                float x0 = word_f(xs[seg]), x1 = word_f(xs[seg + 1]);
                t = x1 != x0 ? (x - x0) / (x1 - x0) : 0;
            }
        }
    }
    p = 15 + npts + 1;
    nout = w[p++];
    for (o = 0; o < nout; o++) {
        int32_t ch, cnt;
        const int32_t *ys;
        if (p + 2 > n) return;
        ch = w[p]; cnt = w[p + 1]; p += 2;
        if (cnt != npts || p + cnt > n) return;
        ys = w + p; p += cnt;
        if (ch == 8) {
            m->background = npts > 1 ? argb_lerp((uint32_t)ys[seg], (uint32_t)ys[seg + 1], t)
                                     : (uint32_t)ys[0];
            m->has |= VT_MOTION_BG;
        } else if (ch != 10) {
            float y0 = word_f(ys[seg]);
            float y1 = npts > 1 ? word_f(ys[seg + 1]) : y0;
            motion_set(m, ch, y0 + (y1 - y0) * t);
        }
    }
}

int view_tree_node_has_worklet(const ViewNode *node)
{
    const VtProp *p = node_prop(node, PROP_WORKLET);
    return p && p->tag == WV_ARR && p->v.arr.nwords > 1;
}

void view_tree_node_motion(const ViewNode *node, VtMotion *out)
{
    const VtProp *p = node_prop(node, PROP_WORKLET);
    memset(out, 0, sizeof(*out));
    out->scale = 1;
    out->alpha = 1;
    if (!p || p->tag != WV_ARR || p->v.arr.nwords < 2)
        return;
    if (p->v.arr.words[0] == WK_BIND)
        eval_bind(p->v.arr.words, p->v.arr.nwords, out);
    else if (p->v.arr.words[0] == WK_INTERP)
        eval_interp(p->v.arr.words, p->v.arr.nwords, out);
}

uint32_t view_tree_motion_rev(void)
{
    return s_motion_rev;
}

/* ---- Op callback ---- */

static void ops_cb(uint8_t op, int32_t id,
                   const char *kind, size_t kind_len,
                   const Wv *props,
                   const int32_t *kids, int32_t nkids,
                   const OpEdit *edits, int32_t nedits,
                   void *ctx)
{
    HtSlot *slot;
    (void)ctx;

    switch (op) {
    case OP_CREATE: {
        slot = ht_insert(id);
        if (!slot)
            return;
        if (kind && kind_len > 0) {
            size_t copy_len = kind_len < 63 ? kind_len : 63;
            memcpy(slot->node.kind, kind, copy_len);
            slot->node.kind[copy_len] = '\0';
        }
        node_set_props(&slot->node, props);
        extract_force_value(&slot->node, props);
        node_set_children(&slot->node, kids, nkids);
        slot->node.gen = ++s_rev;
        slot->node.props_rev = slot->node.gen;
        slot->node.children_rev = slot->node.gen;
        break;
    }
    case OP_UPDATE: {
        slot = ht_find(id);
        if (!slot)
            return;
        node_merge_props(&slot->node, props);
        extract_force_value(&slot->node, props);
        slot->node.props_rev = ++s_rev;
        break;
    }
    case OP_CHILDREN: {
        slot = ht_find(id);
        if (!slot)
            return;
        node_set_children(&slot->node, kids, nkids);
        slot->node.children_rev = ++s_rev;
        break;
    }
    case OP_DELETE: {
        /* DELETE op: kids list contains ids to remove */
        int32_t i;
        for (i = 0; i < nkids; i++)
            detach_node(kids[i]);
        break;
    }
    case OP_ROOT:
        s_root = id;
        break;
    case OP_FOCUS:
        s_focused = id;
        s_focus_request = id;
        break;
    case OP_REQUESTFRAME:
        s_frame_requested = 1;
        break;
    case OP_MOTION:
        motion_run(kids, nkids);
        break;
    case OP_CHILDEDITS: {
        slot = ht_find(id);
        if (!slot || nedits <= 0)
            return;
        node_apply_child_edits(&slot->node, edits, nedits);
        slot->node.children_rev = ++s_rev;
        break;
    }
    default:
        break;
    }
}

/* ---- Public API ---- */

void view_tree_init(void)
{
    s_slots = (HtSlot *)calloc(HT_SIZE, sizeof(HtSlot));
    s_root = 0;
    s_focused = 0;
    s_node_count = 0;
    s_frame_requested = 0;
}

void view_tree_destroy(void)
{
    if (s_slots) {
        uint32_t i;
        for (i = 0; i < HT_SIZE; i++) {
            if (s_slots[i].state == SLOT_OCCUPIED)
                node_free(&s_slots[i].node);
        }
        free(s_slots);
        s_slots = NULL;
    }
    s_root = 0;
    s_focused = 0;
    s_node_count = 0;
    free(s_mslots);
    free(s_mset);
    s_mslots = NULL;
    s_mset = NULL;
    s_mcap = 0;
}

void view_tree_apply_ops(const uint8_t *batch, size_t len)
{
    view_tree_lock();
    s_frame_requested = 0;
    wire_walk_ops(batch, len, ops_cb, NULL);
    view_tree_unlock();
}

int32_t view_tree_root(void)
{
    return s_root;
}

const ViewNode *view_tree_get(int32_t id)
{
    HtSlot *s = ht_find(id);
    return s ? &s->node : NULL;
}

const char *view_tree_node_str(const ViewNode *node, uint16_t key)
{
    int32_t i;
    if (!node)
        return NULL;
    for (i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == key && node->props[i].tag == WV_STR)
            return node->props[i].v.str.data;
    }
    return NULL;
}

int view_tree_node_bool(const ViewNode *node, uint16_t key)
{
    int32_t i;
    if (!node)
        return 0;
    for (i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == key) {
            if (node->props[i].tag == WV_BOOL)
                return node->props[i].v.boolean;
            if (node->props[i].tag == WV_I32)
                return node->props[i].v.i32 != 0;
            return 0;
        }
    }
    return 0;
}

const ForceValue *view_tree_node_force_value(const ViewNode *node)
{
    if (!node || !node->force_value.valid)
        return NULL;
    return &node->force_value;
}

int view_tree_node_has_event(const ViewNode *node, const char *event_name)
{
    int32_t i, j;
    if (!node || !event_name)
        return 0;
    for (i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_ON && node->props[i].tag == WV_ARR) {
            for (j = 0; j < node->props[i].v.arr.count; j++) {
                if (node->props[i].v.arr.strings[j] &&
                    strcmp(node->props[i].v.arr.strings[j], event_name) == 0)
                    return 1;
            }
            return 0;
        }
    }
    return 0;
}

int view_tree_find_text(int32_t id, char *buf, size_t bufsz)
{
    const ViewNode *node;
    const char *text;
    size_t len;

    if (!buf || bufsz == 0)
        return 0;
    buf[0] = '\0';

    node = view_tree_get(id);
    if (!node)
        return 0;

    text = view_tree_node_str(node, PROP_TEXT);
    if (text) {
        len = strlen(text);
        if (len >= bufsz)
            len = bufsz - 1;
        memcpy(buf, text, len);
        buf[len] = '\0';
        return (int)len;
    }

    /* Walk children looking for text nodes */
    {
        int32_t i;
        int written = 0;
        for (i = 0; i < node->nchildren && (size_t)written < bufsz - 1; i++) {
            int n = view_tree_find_text(node->children[i],
                                         buf + written,
                                         bufsz - written);
            written += n;
        }
        return written;
    }
}

int view_tree_node_count(void)
{
    return s_node_count;
}

/* ---- Tree dump ---- */

static void dump_node(FILE *out, int32_t id, int depth, int max_depth)
{
    const ViewNode *node;
    const char *text;
    const char *uri;
    int i;

    if (depth > max_depth)
        return;

    node = view_tree_get(id);
    if (!node)
        return;

    for (i = 0; i < depth * 2; i++)
        fputc(' ', out);

    fprintf(out, "%d %s", id, node->kind);

    text = view_tree_node_str(node, PROP_TEXT);
    if (text) {
        fprintf(out, " \"%.60s\"", text);
    }

    text = view_tree_node_str(node, PROP_VALUE);
    if (text) {
        fprintf(out, " value=\"%.60s\"", text);
    }

    uri = view_tree_node_str(node, PROP_URI);
    if (uri) {
        fprintf(out, " <%.80s>", uri);
    }

    /* raw props: key:tag=value (see guest_prop_names.inc for the keys) */
    {
        int32_t pi;
        fprintf(out, " {");
        for (pi = 0; pi < node->prop_count; pi++) {
            const VtProp *p = &node->props[pi];
            if (p->key == PROP_TEXT || p->key == PROP_URI) continue;
            if (p->tag == WV_I32)      fprintf(out, " %u:i=%d", p->key, (int)p->v.i32);
            else if (p->tag == WV_I64) fprintf(out, " %u:l=%d", p->key, (int)p->v.i64);
            else if (p->tag == WV_BOOL) fprintf(out, " %u:b=%d", p->key, p->v.boolean);
            else if (p->tag == WV_F64) fprintf(out, " %u:f=%g", p->key, p->v.f64);
            else if (p->tag == WV_STR) fprintf(out, " %u:s=%.24s", p->key, p->v.str.data ? p->v.str.data : "");
            else if (p->tag == WV_RECT) fprintf(out, " %u:r=%g,%g,%g,%g", p->key, p->v.rect[0], p->v.rect[1], p->v.rect[2], p->v.rect[3]);
            else if (p->tag == WV_ARR) fprintf(out, " %u:a[%d]", p->key, (int)p->v.arr.count);
            else                  fprintf(out, " %u:t%u", p->key, p->tag);
        }
        fprintf(out, " }");
    }

    if (view_tree_node_has_event(node, "press"))
        fprintf(out, " [press]");
    if (view_tree_node_has_event(node, "changeText"))
        fprintf(out, " [input]");
    if (view_tree_node_has_event(node, "submit"))
        fprintf(out, " [submit]");

    fputc('\n', out);

    for (i = 0; i < node->nchildren; i++)
        dump_node(out, node->children[i], depth + 1, max_depth);
}

void view_tree_dump(FILE *out)
{
    if (!out)
        out = stderr;
    if (s_root == 0 || !view_tree_get(s_root)) {
        fprintf(out, "TREE-EMPTY\n");
        return;
    }
    fprintf(out, "--- View Tree (%d nodes, root=%d) ---\n",
            s_node_count, s_root);
    dump_node(out, s_root, 0, 64);
    fprintf(out, "--- End Tree ---\n");
}
