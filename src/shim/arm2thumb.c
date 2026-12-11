/*
 * arm2thumb.c -- single-instruction ARM (A32) -> Thumb-2 (T32) translator.
 * See arm2thumb.h for why this exists.
 *
 * Portable C, no OS dependencies.  Every translated instruction is
 * differential-tested against the original on an emulator
 * (tools/a2t_test), so please re-run that after touching encodings.
 *
 * Conventions used by the generated code:
 *   - conditional instructions become "b<inverse cond> skip; body; skip:"
 *     (no IT blocks, so flag-setting behaviour stays explicit);
 *   - reads of PC are materialised as constants (addr + 8);
 *   - a scratch register, when one is needed, is saved at [sp, #-128];
 *   - control leaves the snippet with an interworking jump back to the
 *     ORIGINAL code (ARM state), so return addresses, jump tables and
 *     function pointers keep their original values.
 */
#include "arm2thumb.h"

typedef struct {
    uint16_t *o;
    int       n;          /* halfwords emitted */
    uint32_t  out_addr;
    int       unsup;
} X;

#define END   A2T_END
#define SCRATCH_OFF 0x80

static void e16(X *x, uint32_t h) { x->o[x->n++] = (uint16_t)h; }
static void e32(X *x, uint32_t a, uint32_t b) { e16(x, a); e16(x, b); }
static uint32_t cur(const X *x) { return x->out_addr + 2u * (uint32_t)x->n; }
static int unsup(X *x) { x->unsup = 1; return 0; }

static void movw(X *x, int rd, uint32_t v)
{
    e32(x, 0xF240 | ((v >> 11) & 1) << 10 | ((v >> 12) & 0xF),
           ((v >> 8) & 7) << 12 | (uint32_t)rd << 8 | (v & 0xFF));
}
static void movt(X *x, int rd, uint32_t v)
{
    e32(x, 0xF2C0 | ((v >> 11) & 1) << 10 | ((v >> 12) & 0xF),
           ((v >> 8) & 7) << 12 | (uint32_t)rd << 8 | (v & 0xFF));
}
static void mov32(X *x, int rd, uint32_t v)
{
    movw(x, rd, v & 0xFFFF);
    if (v >> 16) movt(x, rd, v >> 16);
}

/* ldr.w pc, [pc, #n] ; .word dest  -- interworking, clobbers nothing */
static void jump_abs(X *x, uint32_t dest)
{
    if (cur(x) & 2) {
        e32(x, 0xF8DF, 0xF004);
        e16(x, 0xBF00);
    } else {
        e32(x, 0xF8DF, 0xF000);
    }
    e16(x, dest & 0xFFFF);
    e16(x, dest >> 16);
}

static void save_scratch(X *x, int t)    { e32(x, 0xF84D, (uint32_t)t << 12 | 0xC00 | SCRATCH_OFF); }
static void restore_scratch(X *x, int t) { e32(x, 0xF85D, (uint32_t)t << 12 | 0xC00 | SCRATCH_OFF); }

static int pick(uint32_t used, int max)
{
    int r;
    for (r = 0; r <= max; r++)
        if (!((used >> r) & 1)) return r;
    return -1;
}

static uint32_t ror32(uint32_t v, unsigned n)
{
    n &= 31;
    return n ? (v >> n) | (v << (32 - n)) : v;
}

/* Thumb-2 modified immediate: returns i:imm3:imm8 or -1 */
static int thumb_imm(uint32_t v)
{
    uint32_t b = v & 0xFF;
    unsigned rot;
    if (v < 256) return (int)v;
    if (v == (b | b << 16)) return (int)(0x100 | b);
    if (v == (b << 8 | b << 24)) return (int)(0x200 | ((v >> 8) & 0xFF));
    if (v == (b | b << 8 | b << 16 | b << 24)) return (int)(0x300 | b);
    for (rot = 8; rot < 32; rot++) {
        uint32_t u = (v << rot) | (v >> (32 - rot));   /* rotate left */
        if (u < 256 && (u & 0x80))
            return (int)(rot << 7 | (u & 0x7F));
    }
    return -1;
}

/* ---- T32 data-processing emitters ------------------------------------ */

/* op: T32 opcode (AND 0, BIC 1, ORR 2, ORN 3, EOR 4, ADD 8, ADC 10, SBC 11,
 * SUB 13, RSB 14) */
static void t_dp_reg(X *x, int op, int s, int rd, int rn, int rm, int type, int imm5)
{
    e32(x, 0xEA00 | (uint32_t)op << 5 | (uint32_t)s << 4 | (uint32_t)rn,
           ((uint32_t)imm5 >> 2) << 12 | (uint32_t)rd << 8 | ((uint32_t)imm5 & 3) << 6 |
           (uint32_t)type << 4 | (uint32_t)rm);
}
static void t_dp_imm(X *x, int op, int s, int rd, int rn, int enc)
{
    e32(x, 0xF000 | ((uint32_t)enc >> 11) << 10 | (uint32_t)op << 5 | (uint32_t)s << 4 | (uint32_t)rn,
           (((uint32_t)enc >> 8) & 7) << 12 | (uint32_t)rd << 8 | ((uint32_t)enc & 0xFF));
}
/* ADDW / SUBW rd, rn, #imm12 (no flags) */
static void t_addsub12(X *x, int rd, int rn, int add, uint32_t imm)
{
    e32(x, (add ? 0xF200u : 0xF2A0u) | ((imm >> 11) & 1) << 10 | (uint32_t)rn,
           ((imm >> 8) & 7) << 12 | (uint32_t)rd << 8 | (imm & 0xFF));
}
static void t_mov_reg(X *x, int rd, int rm)   /* 16-bit MOV, any registers, no flags */
{
    e16(x, 0x4600 | ((uint32_t)rd >> 3) << 7 | (uint32_t)rm << 3 | ((uint32_t)rd & 7));
}

/* Map an ARM data-processing opcode onto (T32 op, rd, rn, s). Returns 0 if
 * there is no direct equivalent (RSC). */
static int map_dp(int op, int *top, int *rd, int *rn, int *s)
{
    switch (op) {
    case 0:  *top = 0;  break;                         /* AND */
    case 1:  *top = 4;  break;                         /* EOR */
    case 2:  *top = 13; break;                         /* SUB */
    case 3:  *top = 14; break;                         /* RSB */
    case 4:  *top = 8;  break;                         /* ADD */
    case 5:  *top = 10; break;                         /* ADC */
    case 6:  *top = 11; break;                         /* SBC */
    case 8:  *top = 0;  *rd = 15; *s = 1; break;       /* TST */
    case 9:  *top = 4;  *rd = 15; *s = 1; break;       /* TEQ */
    case 10: *top = 13; *rd = 15; *s = 1; break;       /* CMP */
    case 11: *top = 8;  *rd = 15; *s = 1; break;       /* CMN */
    case 12: *top = 2;  break;                         /* ORR */
    case 13: *top = 2;  *rn = 15; break;               /* MOV */
    case 14: *top = 1;  break;                         /* BIC */
    case 15: *top = 3;  *rn = 15; break;               /* MVN */
    default: return 0;
    }
    return 1;
}

static int is_logical(int op)
{
    return op == 0 || op == 1 || op == 8 || op == 9 || op == 12 || op == 13 ||
           op == 14 || op == 15;
}

static void emit_dp_reg(X *x, int op, int s, int rd, int rn, int rm, int type, int imm5)
{
    int top = 0;
    if (op == 13 && !s && type == 0 && imm5 == 0) { t_mov_reg(x, rd, rm); return; }
    if ((op == 4 || op == 2) && !s && rd == 13 && rn != 13) {
        /* T32 cannot write SP from a non-SP base in one instruction */
        t_mov_reg(x, 13, rn);
        rn = 13;
    }
    if (!map_dp(op, &top, &rd, &rn, &s)) { unsup(x); return; }
    t_dp_reg(x, top, s, rd, rn, rm, type, imm5);
}

static void emit_dp_imm(X *x, int op, int s, int rd, int rn, uint32_t v, int rot)
{
    int top = 0, enc = thumb_imm(v);
    int test = (op >= 8 && op <= 11);

    if (rot != 0 && s && is_logical(op) && (enc < 0 || enc < 0x400)) {
        /* ARM sets C to bit 31 of the rotated constant.  T32 only does that
           for its own rotated encodings, so go through a register operand
           with "ror #1", whose carry-out is bit 31 of the operand. */
        int t;
        if (!test && rd == 13) { unsup(x); return; }
        t = pick(((op == 13 || op == 15) ? 0 : 1u << rn) | (test ? 0 : (1u << rd)) | 0xE000, 12);
        save_scratch(x, t);
        mov32(x, t, (v << 1) | (v >> 31));
        if (!map_dp(op, &top, &rd, &rn, &s)) { unsup(x); return; }
        t_dp_reg(x, top, s, rd, rn, t, 3, 1);
        restore_scratch(x, t);
        return;
    }
    if ((op == 4 || op == 2) && !s && rd == 13 && rn != 13) {
        t_mov_reg(x, 13, rn);
        rn = 13;
    }
    if (enc < 0) {
        int t;
        if (!s && !test) {
            if (op == 13) { mov32(x, rd, v); return; }
            if (op == 15) { mov32(x, rd, ~v); return; }
            if ((op == 4 || op == 2) && v < 4096) { t_addsub12(x, rd, rn, op == 4, v); return; }
            if (op == 0 && thumb_imm(~v) >= 0) { t_dp_imm(x, 1, 0, rd, rn, thumb_imm(~v)); return; }
            if (op == 14 && thumb_imm(~v) >= 0) { t_dp_imm(x, 0, 0, rd, rn, thumb_imm(~v)); return; }
        }
        if (s && is_logical(op)) { unsup(x); return; }
        if (!test && rd == 13) { unsup(x); return; }
        t = pick((1u << rn) | (test ? 0 : (1u << rd)) | 0xE000, 12);
        save_scratch(x, t);
        mov32(x, t, v);
        emit_dp_reg(x, op, s, rd, rn, t, 0, 0);
        restore_scratch(x, t);
        return;
    }
    if (!map_dp(op, &top, &rd, &rn, &s)) { unsup(x); return; }
    t_dp_imm(x, top, s, rd, rn, enc);
}

/* ---- data processing --------------------------------------------------- */

static int x_dp(X *x, uint32_t a, uint32_t w)
{
    int I = (w >> 25) & 1, op = (w >> 21) & 0xF, S = (w >> 20) & 1;
    int rn = (w >> 16) & 0xF, rd = (w >> 12) & 0xF, rm = w & 0xF, rs = (w >> 8) & 0xF;
    int type = (w >> 5) & 3, imm5 = (w >> 7) & 0x1F;
    int test = (op >= 8 && op <= 11);
    int uses_rn = !(op == 13 || op == 15);
    int regshift = !I && (w & 0x10);
    uint32_t v = ror32(w & 0xFF, 2 * ((w >> 8) & 0xF));
    int rot = (w >> 8) & 0xF;
    uint32_t others;
    int pc_rn, pc_rm, t, saved;

    /* --- PC as destination: a computed branch --- */
    if (rd == 15 && !test) {
        uint32_t used;
        if (S) return unsup(x);
        if (op == 13 && !I && (w & 0xFF0) == 0) {          /* mov pc, rm */
            if (rm == 15) return unsup(x);
            e16(x, 0x4700 | (uint32_t)rm << 3);
            return END;
        }
        used = (uses_rn ? 1u << rn : 0) | (!I ? 1u << rm : 0) | (regshift ? 1u << rs : 0);
        if (used & (1u << 13)) return unsup(x);
        t = pick(used, 7);
        e16(x, 0xB081);                         /* sub sp, #4        */
        e16(x, 0xB400 | 1u << t);               /* push {t}          */
        x_dp(x, a, (w & ~0xF000u) | (uint32_t)t << 12);
        e16(x, 0x9001 | (uint32_t)t << 8);      /* str t, [sp, #4]   */
        e16(x, 0xBC00 | 1u << t);               /* pop {t}           */
        e16(x, 0xBD00);                         /* pop {pc}          */
        return END;
    }

    if (regshift && (rs == 15 || rm == 15 || (uses_rn && rn == 15) )) return unsup(x);

    /* --- PC as a source operand --- */
    pc_rn = uses_rn && rn == 15;
    pc_rm = !I && rm == 15;
    if (pc_rn || pc_rm) {
        uint32_t pcval = a + 8, w2 = w;
        if (I && !S && (op == 4 || op == 2)) {              /* adr */
            mov32(x, rd, op == 4 ? pcval + v : pcval - v);
            return 0;
        }
        if (op == 13 && !I && !S && (w & 0xFF0) == 0) {     /* mov rd, pc */
            mov32(x, rd, pcval);
            return 0;
        }
        others = ((uses_rn && rn != 15) ? 1u << rn : 0) | ((!I && rm != 15) ? 1u << rm : 0);
        saved = 0;
        if (!test && !((others >> rd) & 1) && rd != 13) {
            t = rd;
        } else {
            if (!test && rd == 13) return unsup(x);
            t = pick(others | (test ? 0 : 1u << rd) | 0xE000, 12);
            saved = 1;
            save_scratch(x, t);
        }
        mov32(x, t, pcval);
        if (pc_rn) w2 = (w2 & ~0xF0000u) | (uint32_t)t << 16;
        if (pc_rm) w2 = (w2 & ~0xFu) | (uint32_t)t;
        x_dp(x, a, w2);
        if (saved) restore_scratch(x, t);
        return 0;
    }

    /* --- register-shifted register --- */
    if (regshift) {
        int sflag = (S && is_logical(op)) ? 1 : 0;
        if (op == 13) {
            e32(x, 0xFA00 | (uint32_t)type << 5 | (uint32_t)S << 4 | (uint32_t)rm,
                   0xF000 | (uint32_t)rd << 8 | (uint32_t)rs);
            return 0;
        }
        if (op == 15) {
            e32(x, 0xFA00 | (uint32_t)type << 5 | (uint32_t)S << 4 | (uint32_t)rm,
                   0xF000 | (uint32_t)rd << 8 | (uint32_t)rs);
            t_dp_reg(x, 3, S, rd, 15, rd, 0, 0);
            return 0;
        }
        if (op == 7) return unsup(x);
        saved = 0;
        if (!test && rd != rn && rd != 13 && rd != 15) {
            t = rd;
        } else {
            if (!test && rd == 13) return unsup(x);
            t = pick((1u << rn) | (1u << rm) | (1u << rs) | (test ? 0 : 1u << rd) | 0xE000, 12);
            saved = 1;
            save_scratch(x, t);
        }
        e32(x, 0xFA00 | (uint32_t)type << 5 | (uint32_t)sflag << 4 | (uint32_t)rm,
               0xF000 | (uint32_t)t << 8 | (uint32_t)rs);
        emit_dp_reg(x, op, S, rd, rn, t, 0, 0);
        if (saved) restore_scratch(x, t);
        return 0;
    }

    /* --- RSC: rd = op2 - rn - !C  ==  op2 + ~rn + C --- */
    if (op == 7) {
        if (rd == 13 || rd == 15) return unsup(x);
        if (I) {
            int enc = thumb_imm(v);
            if (enc < 0) return unsup(x);
            t_dp_reg(x, 3, 0, rd, 15, rn, 0, 0);            /* mvn rd, rn */
            t_dp_imm(x, 10, S, rd, rd, enc);                /* adc rd, rd, #imm */
        } else {
            saved = 0;
            if (rd != rm) {
                t = rd;
            } else {
                t = pick((1u << rn) | (1u << rm) | (1u << rd) | 0xE000, 12);
                saved = 1;
                save_scratch(x, t);
            }
            t_dp_reg(x, 3, 0, t, 15, rn, 0, 0);             /* mvn t, rn */
            t_dp_reg(x, 10, S, rd, t, rm, type, imm5);      /* adc rd, t, rm, shift */
            if (saved) restore_scratch(x, t);
        }
        return 0;
    }

    if (I) emit_dp_imm(x, op, S, rd, rn, v, rot);
    else   emit_dp_reg(x, op, S, rd, rn, rm, type, imm5);
    return 0;
}

/* ---- memory access ----------------------------------------------------- */

enum { K_STR, K_LDR, K_STRB, K_LDRB, K_STRH, K_LDRH, K_LDRSB, K_LDRSH };
static const uint16_t base12[] = { 0xF8C0, 0xF8D0, 0xF880, 0xF890, 0xF8A0, 0xF8B0, 0xF990, 0xF9B0 };
static const uint16_t base8[]  = { 0xF840, 0xF850, 0xF800, 0xF810, 0xF820, 0xF830, 0xF910, 0xF930 };

typedef struct { int rn, P, U, W, isreg, rm, stype, simm; uint32_t imm; } AM;

static void mem_imm12(X *x, int k, int rt, int rn, uint32_t imm)
{
    e32(x, base12[k] | (uint32_t)rn, (uint32_t)rt << 12 | imm);
}
static void mem_imm8(X *x, int k, int rt, int rn, uint32_t imm8, int P, int U, int W)
{
    e32(x, base8[k] | (uint32_t)rn,
           (uint32_t)rt << 12 | 0x800 | (uint32_t)P << 10 | (uint32_t)U << 9 | (uint32_t)W << 8 | imm8);
}
static void mem_reg(X *x, int k, int rt, int rn, int rm, int sh)
{
    e32(x, base8[k] | (uint32_t)rn, (uint32_t)rt << 12 | (uint32_t)sh << 4 | (uint32_t)rm);
}

static int x_mem(X *x, uint32_t a, int k, int rt, AM m)
{
    int isload = (k == K_LDR || k == K_LDRB || k == K_LDRH || k == K_LDRSB || k == K_LDRSH);
    int t, saved;

    if (m.isreg && m.rm == 15) return unsup(x);
    if (rt == 15 && k != K_LDR) return unsup(x);
    if (!m.P && m.W) return unsup(x);                       /* LDRT / STRT */

    /* --- load to PC: a branch --- */
    if (rt == 15) {
        uint32_t used;
        if (m.rn == 13 && !m.isreg && !m.P && m.U && m.imm == 4) {
            e16(x, 0xBD00);                                 /* pop {pc} */
            return END;
        }
        if (m.rn == 13 || (m.isreg && m.rm == 13)) {
            int32_t off;
            if (m.isreg || !m.P || m.W) return unsup(x);
            off = (m.U ? (int32_t)m.imm : -(int32_t)m.imm) + 8;
            m.U = off >= 0;
            m.imm = (uint32_t)(off >= 0 ? off : -off);
        }
        used = (m.rn != 15 ? 1u << m.rn : 0) | (m.isreg ? 1u << m.rm : 0);
        t = pick(used, 7);
        e16(x, 0xB081);                         /* sub sp, #4        */
        e16(x, 0xB400 | 1u << t);               /* push {t}          */
        x_mem(x, a, K_LDR, t, m);
        e16(x, 0x9001 | (uint32_t)t << 8);      /* str t, [sp, #4]   */
        e16(x, 0xBC00 | 1u << t);               /* pop {t}           */
        e16(x, 0xBD00);                         /* pop {pc}          */
        return END;
    }

    /* --- PC-relative --- */
    if (m.rn == 15) {
        if (m.W || !m.P) return unsup(x);
        saved = 0;
        if (!m.isreg) {
            uint32_t addr = m.U ? a + 8 + m.imm : a + 8 - m.imm;
            if (isload) {
                t = rt;
            } else {
                t = pick((1u << rt) | 0xE000, 12);
                saved = 1;
                save_scratch(x, t);
            }
            mov32(x, t, addr);
            mem_imm12(x, k, rt, t, 0);
        } else {
            if (isload && rt != m.rm) {
                t = rt;
            } else {
                t = pick((1u << rt) | (1u << m.rm) | 0xE000, 12);
                saved = 1;
                save_scratch(x, t);
            }
            mov32(x, t, a + 8);
            m.rn = t;
            x_mem(x, a, k, rt, m);
        }
        if (saved) restore_scratch(x, t);
        return 0;
    }

    /* --- offset addressing, no writeback --- */
    if (m.P && !m.W) {
        if (!m.isreg) {
            if (m.U || m.imm == 0) { mem_imm12(x, k, rt, m.rn, m.imm); return 0; }
            if (m.imm <= 255) { mem_imm8(x, k, rt, m.rn, m.imm, 1, 0, 0); return 0; }
        } else if (m.U && m.stype == 0 && m.simm <= 3) {
            mem_reg(x, k, rt, m.rn, m.rm, m.simm);
            return 0;
        }
        saved = 0;
        if (isload) {
            t = rt;        /* also fine for rt == sp: sp briefly holds the address */
        } else {
            t = pick((1u << rt) | (1u << m.rn) | (m.isreg ? 1u << m.rm : 0) | 0xE000, 12);
            saved = 1;
            save_scratch(x, t);
        }
        if (!m.isreg) t_addsub12(x, t, m.rn, 0, m.imm);
        else t_dp_reg(x, m.U ? 8 : 13, 0, t, m.rn, m.rm, m.stype, m.simm);
        mem_imm12(x, k, rt, t, 0);
        if (saved) restore_scratch(x, t);
        return 0;
    }

    /* --- pre-indexed --- */
    if (m.P && m.W) {
        if (!m.isreg && m.imm <= 255) { mem_imm8(x, k, rt, m.rn, m.imm, 1, m.U, 1); return 0; }
        if (rt == m.rn) return unsup(x);
        if (!m.isreg) t_addsub12(x, m.rn, m.rn, m.U, m.imm);
        else t_dp_reg(x, m.U ? 8 : 13, 0, m.rn, m.rn, m.rm, m.stype, m.simm);
        mem_imm12(x, k, rt, m.rn, 0);
        return 0;
    }

    /* --- post-indexed --- */
    if (!m.isreg && m.imm <= 255) { mem_imm8(x, k, rt, m.rn, m.imm, 0, m.U, 1); return 0; }
    if (rt == m.rn) return unsup(x);
    if (m.isreg && isload && rt == m.rm) {
        /* the load would destroy the index: update the base first */
        t = pick((1u << rt) | (1u << m.rn) | 0xE000, 12);
        save_scratch(x, t);
        t_mov_reg(x, t, m.rn);
        t_dp_reg(x, m.U ? 8 : 13, 0, m.rn, m.rn, m.rm, m.stype, m.simm);
        mem_imm12(x, k, rt, t, 0);
        restore_scratch(x, t);
        return 0;
    }
    mem_imm12(x, k, rt, m.rn, 0);
    if (!m.isreg) t_addsub12(x, m.rn, m.rn, m.U, m.imm);
    else t_dp_reg(x, m.U ? 8 : 13, 0, m.rn, m.rn, m.rm, m.stype, m.simm);
    return 0;
}

static int x_ldrstr(X *x, uint32_t a, uint32_t w)
{
    AM m;
    int L = (w >> 20) & 1, B = (w >> 22) & 1;
    m.rn = (w >> 16) & 0xF; m.P = (w >> 24) & 1; m.U = (w >> 23) & 1; m.W = (w >> 21) & 1;
    m.isreg = (w >> 25) & 1; m.rm = w & 0xF; m.stype = (w >> 5) & 3; m.simm = (w >> 7) & 0x1F;
    m.imm = w & 0xFFF;
    return x_mem(x, a, L ? (B ? K_LDRB : K_LDR) : (B ? K_STRB : K_STR), (w >> 12) & 0xF, m);
}

/* LDRD / STRD */
static int x_dual(X *x, uint32_t a, int L, int rt, AM m)
{
    int rt2 = rt + 1, t, saved = 0;
    uint32_t hw1base = 0xE840 | (uint32_t)L << 4;

    if ((rt & 1) || rt2 >= 15 || rt == 13 || rt2 == 13) return unsup(x);
    if (m.isreg && m.rm == 15) return unsup(x);
    if (!m.P && m.W) return unsup(x);
    if (m.rn == 15 && (m.W || !m.P)) return unsup(x);

    if (m.rn != 15 && !m.isreg && (m.imm & 3) == 0) {
        /* direct: P/U/W map straight across, post-index needs W=1 in T32 */
        e32(x, hw1base | (uint32_t)m.P << 8 | (uint32_t)m.U << 7 | (uint32_t)(m.P ? m.W : 1) << 5 | (uint32_t)m.rn,
               (uint32_t)rt << 12 | (uint32_t)rt2 << 8 | (m.imm >> 2));
        return 0;
    }
    if (m.P && !m.W) {
        /* compute the address into a temporary */
        if (L && rt != 13) {
            t = rt;
        } else {
            t = pick((1u << rt) | (1u << rt2) | (m.rn != 15 ? 1u << m.rn : 0) |
                     (m.isreg ? 1u << m.rm : 0) | 0xE000, 12);
            saved = 1;
            save_scratch(x, t);
        }
        if (m.rn == 15) {
            if (!m.isreg) {
                mov32(x, t, m.U ? a + 8 + m.imm : a + 8 - m.imm);
            } else {
                if (t == m.rm) {           /* load with rt == rm */
                    int t2 = pick((1u << rt) | (1u << rt2) | (1u << m.rm) | 0xE000, 12);
                    save_scratch(x, t2);
                    mov32(x, t2, a + 8);
                    t_dp_reg(x, m.U ? 8 : 13, 0, t, t2, m.rm, 0, 0);
                    restore_scratch(x, t2);
                } else {
                    mov32(x, t, a + 8);
                    t_dp_reg(x, m.U ? 8 : 13, 0, t, t, m.rm, 0, 0);
                }
            }
        } else if (!m.isreg) {
            t_addsub12(x, t, m.rn, m.U, m.imm);
        } else {
            t_dp_reg(x, m.U ? 8 : 13, 0, t, m.rn, m.rm, 0, 0);
        }
        e32(x, hw1base | 1u << 8 | 1u << 7 | (uint32_t)t, (uint32_t)rt << 12 | (uint32_t)rt2 << 8);
        if (saved) restore_scratch(x, t);
        return 0;
    }
    if (rt == m.rn || rt2 == m.rn) return unsup(x);
    if (m.P) {                                              /* pre-indexed */
        if (!m.isreg) t_addsub12(x, m.rn, m.rn, m.U, m.imm);
        else t_dp_reg(x, m.U ? 8 : 13, 0, m.rn, m.rn, m.rm, 0, 0);
        e32(x, hw1base | 1u << 8 | 1u << 7 | (uint32_t)m.rn, (uint32_t)rt << 12 | (uint32_t)rt2 << 8);
        return 0;
    }
    if (m.isreg && L && (rt == m.rm || rt2 == m.rm)) return unsup(x);
    e32(x, hw1base | 1u << 8 | 1u << 7 | (uint32_t)m.rn, (uint32_t)rt << 12 | (uint32_t)rt2 << 8);
    if (!m.isreg) t_addsub12(x, m.rn, m.rn, m.U, m.imm);
    else t_dp_reg(x, m.U ? 8 : 13, 0, m.rn, m.rn, m.rm, 0, 0);
    return 0;
}

/* LDRH/STRH/LDRSB/LDRSH/LDRD/STRD */
static int x_extra(X *x, uint32_t a, uint32_t w)
{
    AM m;
    int L = (w >> 20) & 1, sh = (w >> 5) & 3, rt = (w >> 12) & 0xF;
    m.rn = (w >> 16) & 0xF; m.P = (w >> 24) & 1; m.U = (w >> 23) & 1; m.W = (w >> 21) & 1;
    m.isreg = !((w >> 22) & 1); m.rm = w & 0xF; m.stype = 0; m.simm = 0;
    m.imm = ((w >> 4) & 0xF0) | (w & 0xF);
    if (sh == 1) return x_mem(x, a, L ? K_LDRH : K_STRH, rt, m);
    if (L) return x_mem(x, a, sh == 2 ? K_LDRSB : K_LDRSH, rt, m);
    return x_dual(x, a, sh == 2, rt, m);
}

/* ---- LDM / STM --------------------------------------------------------- */

static int x_block(X *x, uint32_t a, uint32_t w)
{
    int P = (w >> 24) & 1, U = (w >> 23) & 1, S = (w >> 22) & 1, W = (w >> 21) & 1, L = (w >> 20) & 1;
    int rn = (w >> 16) & 0xF;
    uint32_t list = w & 0xFFFF;
    int n = 0, i, k;
    int32_t off;
    int native;
    (void)a;

    for (i = 0; i < 16; i++) n += (list >> i) & 1;
    if (S || n == 0 || rn == 15) return unsup(x);
    if (!L && (list & 0x8000)) return unsup(x);             /* stm with pc */
    if (W && ((list >> rn) & 1)) return unsup(x);

    /* forms T32 has natively: IA and DB, >= 2 registers, no SP in the list */
    native = (P != U) && n >= 2 && !(list & 0x2000) && !((list & 0xC000) == 0xC000);
    if (native) {
        e32(x, (U ? 0xE880u : 0xE900u) | (uint32_t)W << 5 | (uint32_t)L << 4 | (uint32_t)rn, list);
        return (L && (list & 0x8000)) ? END : 0;
    }
    if (L && n == 1 && (list & 0x8000) && rn == 13 && W && !P && U) {
        e16(x, 0xBD00);                                     /* pop {pc} */
        return END;
    }
    if (L && (list & 0x8000)) return unsup(x);
    if (L && (list & 0x2000) && n > 1) return unsup(x);     /* loading SP mid-list */

    /* expand into single loads/stores */
    if (U) off = P ? 4 : 0;
    else   off = P ? -4 * n : -4 * n + 4;
    k = 0;
    /* when the base is in a load list, load it last */
    for (i = 0; i < 16; i++) {
        if (!((list >> i) & 1)) continue;
        if (!(L && i == rn)) {
            int32_t o = off + 4 * k;
            if (o >= 0) mem_imm12(x, L ? K_LDR : K_STR, i, rn, (uint32_t)o);
            else        mem_imm8(x, L ? K_LDR : K_STR, i, rn, (uint32_t)(-o), 1, 0, 0);
        }
        k++;
    }
    if (L && ((list >> rn) & 1)) {
        int32_t o;
        k = 0;
        for (i = 0; i < rn; i++) k += (list >> i) & 1;
        o = off + 4 * k;
        if (o >= 0) mem_imm12(x, K_LDR, rn, rn, (uint32_t)o);
        else        mem_imm8(x, K_LDR, rn, rn, (uint32_t)(-o), 1, 0, 0);
    }
    if (W) t_addsub12(x, rn, rn, U, (uint32_t)(4 * n));
    return 0;
}

/* ---- multiplies, misc, media ------------------------------------------- */

static int x_mul(X *x, uint32_t w)
{
    int op = (w >> 21) & 7, S = (w >> 20) & 1;
    uint32_t hi = (w >> 16) & 0xF, lo = (w >> 12) & 0xF, rs = (w >> 8) & 0xF, rm = w & 0xF;
    if (S) return unsup(x);
    switch (op) {
    case 0: e32(x, 0xFB00 | rm, 0xF000 | hi << 8 | rs); break;                 /* MUL   */
    case 1: e32(x, 0xFB00 | rm, lo << 12 | hi << 8 | rs); break;               /* MLA   */
    case 2: e32(x, 0xFBE0 | rm, lo << 12 | hi << 8 | 0x60 | rs); break;        /* UMAAL */
    case 3: e32(x, 0xFB00 | rm, lo << 12 | hi << 8 | 0x10 | rs); break;        /* MLS   */
    case 4: e32(x, 0xFBA0 | rm, lo << 12 | hi << 8 | rs); break;               /* UMULL */
    case 5: e32(x, 0xFBE0 | rm, lo << 12 | hi << 8 | rs); break;               /* UMLAL */
    case 6: e32(x, 0xFB80 | rm, lo << 12 | hi << 8 | rs); break;               /* SMULL */
    case 7: e32(x, 0xFBC0 | rm, lo << 12 | hi << 8 | rs); break;               /* SMLAL */
    }
    return 0;
}

static int x_sync(X *x, uint32_t w)
{
    int op = (w >> 20) & 0xF;
    uint32_t rn = (w >> 16) & 0xF, rd = (w >> 12) & 0xF, rt = w & 0xF;
    switch (op) {
    case 0x8: e32(x, 0xE840 | rn, rt << 12 | rd << 8); break;                  /* STREX  */
    case 0x9: e32(x, 0xE850 | rn, rd << 12 | 0xF00); break;                    /* LDREX  */
    case 0xA: e32(x, 0xE8C0 | rn, rt << 12 | (rt + 1) << 8 | 0x70 | rd); break;/* STREXD */
    case 0xB: e32(x, 0xE8D0 | rn, rd << 12 | (rd + 1) << 8 | 0x7F); break;     /* LDREXD */
    case 0xC: e32(x, 0xE8C0 | rn, rt << 12 | 0xF40 | rd); break;               /* STREXB */
    case 0xD: e32(x, 0xE8D0 | rn, rd << 12 | 0xF4F); break;                    /* LDREXB */
    case 0xE: e32(x, 0xE8C0 | rn, rt << 12 | 0xF50 | rd); break;               /* STREXH */
    case 0xF: e32(x, 0xE8D0 | rn, rd << 12 | 0xF5F); break;                    /* LDREXH */
    default: return unsup(x);                                                  /* SWP    */
    }
    return 0;
}

/* bits 27..23 = 00010, bit 20 = 0 */
static int x_misc(X *x, uint32_t a, uint32_t w)
{
    int op = (w >> 21) & 3, op2 = (w >> 4) & 7;
    uint32_t rn = (w >> 16) & 0xF, rd = (w >> 12) & 0xF, rs = (w >> 8) & 0xF, rm = w & 0xF;

    if (w & 0x80) {                                         /* halfword multiplies */
        uint32_t nm = (w >> 5) & 3;                         /* bit6 = y(M), bit5 = x(N) */
        uint32_t xy = ((nm & 1) << 1) | (nm >> 1);          /* T32: bit5 = N, bit4 = M  */
        if (w & 0x10) return unsup(x);
        switch (op) {
        case 0: e32(x, 0xFB10 | rm, rd << 12 | rn << 8 | xy << 4 | rs); break;         /* SMLAxy */
        case 1:
            if (w & 0x20) e32(x, 0xFB30 | rm, 0xF000 | rn << 8 | (nm >> 1) << 4 | rs); /* SMULWy */
            else          e32(x, 0xFB30 | rm, rd << 12 | rn << 8 | (nm >> 1) << 4 | rs); /* SMLAWy */
            break;
        case 2: e32(x, 0xFBC0 | rm, rd << 12 | rn << 8 | 0x80 | xy << 4 | rs); break;  /* SMLALxy */
        case 3: e32(x, 0xFB10 | rm, 0xF000 | rn << 8 | xy << 4 | rs); break;           /* SMULxy */
        }
        return 0;
    }
    switch (op2) {
    case 0:
        if (w & 0x200) return unsup(x);                     /* banked */
        if (op == 0) { e32(x, 0xF3EF, 0x8000 | rd << 8); return 0; }           /* MRS apsr */
        if (op == 1) {                                                         /* MSR apsr */
            uint32_t mask = (w >> 18) & 3;
            if (!mask || rm == 15) return unsup(x);
            e32(x, 0xF380 | rm, 0x8000 | mask << 10);
            return 0;
        }
        return unsup(x);
    case 1:
        if (op == 1) {                                      /* BX */
            if (rm == 15) { jump_abs(x, a + 8); return END; }
            e16(x, 0x4700 | rm << 3);
            return END;
        }
        if (op == 3) { e32(x, 0xFAB0 | rm, 0xF080 | rd << 8 | rm); return 0; } /* CLZ */
        return unsup(x);
    case 3:
        if (op != 1 || rm == 15) return unsup(x);           /* BLX rm */
        if (rm == 14) {
            e32(x, 0xF84D, 0xED04);                         /* str lr, [sp, #-4]! */
            mov32(x, 14, a + 4);
            e16(x, 0xBD00);                                 /* pop {pc} */
        } else {
            mov32(x, 14, a + 4);
            e16(x, 0x4700 | rm << 3);
        }
        return END;
    case 5:                                                 /* QADD/QSUB/QDADD/QDSUB */
        {
            static const uint32_t t[4] = { 0x80, 0xA0, 0x90, 0xB0 };
            e32(x, 0xFA80 | rn, 0xF000 | rd << 8 | t[op] | rm);
        }
        return 0;
    case 7:
        return unsup(x);                                    /* BKPT */
    }
    return unsup(x);
}

static int x_media(X *x, uint32_t w)
{
    int op1 = (w >> 20) & 0x1F, op2 = (w >> 5) & 7;
    uint32_t rn = (w >> 16) & 0xF, rd = (w >> 12) & 0xF, rs = (w >> 8) & 0xF, rm = w & 0xF;

    if ((w & 0x0F800010) == 0x06000010) {                   /* parallel add/sub */
        static const int t1[8] = { 1, 2, 6, 5, 0, -1, -1, 4 };     /* by ARM op2 */
        static const int t2[8] = { -1, 0, 1, 2, -1, 4, 5, 6 };     /* by ARM op1 (bits 22..20) */
        int p = (w >> 20) & 7;
        if (t1[op2] < 0 || t2[p] < 0) return unsup(x);
        e32(x, 0xFA80 | (uint32_t)t1[op2] << 4 | rn, 0xF000 | rd << 8 | (uint32_t)t2[p] << 4 | rm);
        return 0;
    }
    if ((w & 0x0F800010) == 0x06800010) {
        uint32_t imm5 = (w >> 7) & 0x1F;
        if ((w & 0x0FF00030) == 0x06800010) {               /* PKH */
            e32(x, 0xEAC0 | rn, (imm5 >> 2) << 12 | rd << 8 | (imm5 & 3) << 6 | ((w >> 6) & 1) << 5 | rm);
            return 0;
        }
        if ((w & 0x0FF000F0) == 0x06800FB0 && 0) return unsup(x);
        if ((w & 0x0FF00FF0) == 0x06800FB0) {               /* SEL */
            e32(x, 0xFAA0 | rn, 0xF080 | rd << 8 | rm);
            return 0;
        }
        if ((w & 0x0FA00030) == 0x06A00010) {               /* SSAT / USAT */
            uint32_t sat = (w >> 16) & 0x1F, sh = (w >> 6) & 1, u = (w >> 22) & 1;
            e32(x, (u ? 0xF380u : 0xF300u) | sh << 5 | rm,
                   (imm5 >> 2) << 12 | rd << 8 | (imm5 & 3) << 6 | sat);
            return 0;
        }
        if ((w & 0x0FB00FF0) == 0x06A00F30) {               /* SSAT16 / USAT16 */
            uint32_t u = (w >> 22) & 1;
            e32(x, (u ? 0xF3A0u : 0xF320u) | rm, rd << 8 | rn);
            return 0;
        }
        if ((w & 0x0FFF0FF0) == 0x06BF0F30) { e32(x, 0xFA90 | rm, 0xF080 | rd << 8 | rm); return 0; } /* REV   */
        if ((w & 0x0FFF0FF0) == 0x06BF0FB0) { e32(x, 0xFA90 | rm, 0xF090 | rd << 8 | rm); return 0; } /* REV16 */
        if ((w & 0x0FFF0FF0) == 0x06FF0F30) { e32(x, 0xFA90 | rm, 0xF0A0 | rd << 8 | rm); return 0; } /* RBIT  */
        if ((w & 0x0FFF0FF0) == 0x06FF0FB0) { e32(x, 0xFA90 | rm, 0xF0B0 | rd << 8 | rm); return 0; } /* REVSH */
        if ((w & 0x0F8003F0) == 0x06800070) {               /* SXT* / UXT* */
            static const int t[8] = { 2, -1, 4, 0, 3, -1, 5, 1 };  /* by ARM bits 22..20 */
            int p = (w >> 20) & 7;
            uint32_t rot = (w >> 10) & 3;
            if (t[p] < 0) return unsup(x);
            e32(x, 0xFA00 | (uint32_t)t[p] << 4 | rn, 0xF080 | rd << 8 | rot << 4 | rm);
            return 0;
        }
        return unsup(x);
    }
    if ((w & 0x0F800010) == 0x07000010) {                   /* signed multiplies, divide */
        /* here: rd = bits 19..16, ra = bits 15..12, rm = bits 11..8, rn = bits 3..0 */
        uint32_t d = rn, ra = rd, m = rs, n = rm, xr = (w >> 5) & 1;
        switch (op1) {
        case 0x10:
            if (op2 <= 1) { e32(x, 0xFB20 | n, ra << 12 | d << 8 | xr << 4 | m); return 0; }      /* SMLAD/SMUAD */
            if (op2 <= 3) { e32(x, 0xFB40 | n, ra << 12 | d << 8 | xr << 4 | m); return 0; }      /* SMLSD/SMUSD */
            return unsup(x);
        case 0x11:
            if (op2 == 0) { e32(x, 0xFB90 | n, 0xF0F0 | d << 8 | m); return 0; }                  /* SDIV */
            return unsup(x);
        case 0x13:
            if (op2 == 0) { e32(x, 0xFBB0 | n, 0xF0F0 | d << 8 | m); return 0; }                  /* UDIV */
            return unsup(x);
        case 0x14:
            if (op2 <= 1) { e32(x, 0xFBC0 | n, ra << 12 | d << 8 | 0xC0 | xr << 4 | m); return 0; } /* SMLALD */
            if (op2 <= 3) { e32(x, 0xFBD0 | n, ra << 12 | d << 8 | 0xC0 | xr << 4 | m); return 0; } /* SMLSLD */
            return unsup(x);
        case 0x15:
            if (op2 <= 1) { e32(x, 0xFB50 | n, ra << 12 | d << 8 | xr << 4 | m); return 0; }      /* SMMLA/SMMUL */
            if (op2 >= 6) { e32(x, 0xFB60 | n, ra << 12 | d << 8 | xr << 4 | m); return 0; }      /* SMMLS */
            return unsup(x);
        }
        return unsup(x);
    }
    if ((w & 0x0FF000F0) == 0x07800010) {                   /* USAD8 / USADA8 */
        e32(x, 0xFB70 | rm, rd << 12 | rn << 8 | rs);
        return 0;
    }
    if ((w & 0x0FA00070) == 0x07A00050) {                   /* SBFX / UBFX */
        uint32_t lsb = (w >> 7) & 0x1F, wm1 = (w >> 16) & 0x1F, u = (w >> 22) & 1;
        e32(x, (u ? 0xF3C0u : 0xF340u) | rm, (lsb >> 2) << 12 | rd << 8 | (lsb & 3) << 6 | wm1);
        return 0;
    }
    if ((w & 0x0FE00070) == 0x07C00010) {                   /* BFI / BFC */
        uint32_t lsb = (w >> 7) & 0x1F, msb = (w >> 16) & 0x1F;
        e32(x, 0xF360 | rm, (lsb >> 2) << 12 | rd << 8 | (lsb & 3) << 6 | msb);
        return 0;
    }
    return unsup(x);
}

/* ---- coprocessor (VFP) ------------------------------------------------- */

static int x_coproc(X *x, uint32_t a, uint32_t w)
{
    uint32_t w2 = (w & 0x0FFFFFFF) | 0xE0000000;
    int rn = (w >> 16) & 0xF;

    if ((w & 0x0F000000) == 0x0F000000) return unsup(x);    /* SVC */
    if ((w & 0x0E000000) == 0x0C000000 && (w & 0x0FE00000) != 0x0C400000 && rn == 15) {
        int t;
        /* only the literal forms of VLDR/VSTR/LDC (P=1, W=0) */
        if ((w & 0x01200000) != 0x01000000) return unsup(x);
        t = pick(0xE000, 12);
        save_scratch(x, t);
        mov32(x, t, a + 8);
        w2 = (w2 & ~0xF0000u) | (uint32_t)t << 16;
        e32(x, w2 >> 16, w2 & 0xFFFF);
        restore_scratch(x, t);
        return 0;
    }
    e32(x, w2 >> 16, w2 & 0xFFFF);
    return 0;
}

/* ---- unconditional space (cond = 1111) --------------------------------- */

static int x_uncond(X *x, uint32_t a, uint32_t w)
{
    if ((w & 0xFE000000) == 0xFA000000) {                   /* BLX imm */
        int32_t off = (int32_t)(w << 8) >> 6;
        uint32_t target = a + 8 + (uint32_t)off + (((w >> 24) & 1) << 1);
        mov32(x, 14, a + 4);
        jump_abs(x, target | 1);
        return END;
    }
    if ((w & 0xFE000000) == 0xF2000000) {                   /* NEON data processing */
        e32(x, 0xEF00 | ((w >> 24) & 1) << 12 | ((w >> 16) & 0xFF), w & 0xFFFF);
        return 0;
    }
    if ((w & 0xFF100000) == 0xF4000000) {                   /* NEON load/store */
        if (((w >> 16) & 0xF) == 15) return unsup(x);
        e32(x, 0xF900 | ((w >> 16) & 0xFF), w & 0xFFFF);
        return 0;
    }
    if ((w & 0xFC30F000) == 0xF410F000) {                   /* PLD / PLDW / PLI: hints */
        e16(x, 0xBF00);
        return 0;
    }
    if ((w & 0xFFFFFF00) == 0xF57FF000) {
        uint32_t op = (w >> 4) & 0xF, opt = w & 0xF;
        if (op == 1) { e32(x, 0xF3BF, 0x8F2F); return 0; }              /* CLREX */
        if (op == 4) { e32(x, 0xF3BF, 0x8F40 | opt); return 0; }        /* DSB   */
        if (op == 5) { e32(x, 0xF3BF, 0x8F50 | opt); return 0; }        /* DMB   */
        if (op == 6) { e32(x, 0xF3BF, 0x8F60 | opt); return 0; }        /* ISB   */
    }
    return unsup(x);
}

/* ---- top level --------------------------------------------------------- */

static int x_insn(X *x, uint32_t a, uint32_t w)
{
    uint32_t top = (w >> 25) & 7;
    int op = (w >> 21) & 0xF, S = (w >> 20) & 1;

    switch (top) {
    case 0:
        if ((w & 0x90) == 0x90) {
            if ((w & 0x60) == 0) {
                if (!((w >> 24) & 1)) return x_mul(x, w);
                return x_sync(x, w);
            }
            return x_extra(x, a, w);
        }
        if (op >= 8 && op <= 11 && !S) return x_misc(x, a, w);
        return x_dp(x, a, w);
    case 1:
        if (op >= 8 && op <= 11 && !S) {
            uint32_t imm16 = ((w >> 4) & 0xF000) | (w & 0xFFF);
            int rd = (w >> 12) & 0xF;
            if (rd == 15) return unsup(x);
            if (op == 8)  { movw(x, rd, imm16); return 0; }
            if (op == 10) { movt(x, rd, imm16); return 0; }
            return unsup(x);                                /* MSR immediate */
        }
        return x_dp(x, a, w);
    case 2:
        return x_ldrstr(x, a, w);
    case 3:
        if (w & 0x10) return x_media(x, w);
        return x_ldrstr(x, a, w);
    case 4:
        return x_block(x, a, w);
    case 5: {
        int32_t off = (int32_t)(w << 8) >> 6;
        if ((w >> 24) & 1) mov32(x, 14, a + 4);             /* BL */
        jump_abs(x, a + 8 + (uint32_t)off);
        return END;
    }
    default:
        return x_coproc(x, a, w);
    }
}

int a2t_translate_insn(uint32_t addr, uint32_t w, uint32_t out_addr,
                       uint8_t *out, int *flags)
{
    uint16_t buf[A2T_MAX_BYTES / 2 + 32];
    X x;
    uint32_t cond = w >> 28;
    int r, i, fl = 0;

    x.o = buf; x.n = 0; x.out_addr = out_addr; x.unsup = 0;

    if (cond == 0xF) {
        r = x_uncond(&x, addr, w);
    } else if (cond == 0xE) {
        r = x_insn(&x, addr, w);
    } else {
        int at = x.n, dist;
        e16(&x, 0);
        r = x_insn(&x, addr, w);
        dist = x.n - at - 2;
        buf[at] = (uint16_t)(0xD000 | ((cond ^ 1) << 8) | ((uint32_t)dist & 0xFF));
        r = 0;                                              /* may fall through */
    }

    if (x.unsup || x.n * 2 > A2T_MAX_BYTES - 16) {
        x.n = 0;
        jump_abs(&x, addr);
        fl = A2T_UNSUPPORTED | A2T_END;
    } else if (r & END) {
        fl = A2T_END;
    } else {
        jump_abs(&x, addr + 4);
    }
    if (x.n & 1) e16(&x, 0xBF00);
    for (i = 0; i < x.n; i++) {
        out[2 * i] = (uint8_t)(buf[i] & 0xFF);
        out[2 * i + 1] = (uint8_t)(buf[i] >> 8);
    }
    if (flags) *flags = fl;
    return x.n * 2;
}
