/* regfuzz: writes a GameCube program (.dol) of random straight-line cases,
 * to check which registers the recompiler keeps, flushes, discards and
 * saves around calls. Each case loads every register, runs a few dozen
 * random instructions over them (integer, carry, overflow, condition
 * register, floating point in each rounding mode, sums that are ties but
 * for what a double leaves out, divisions, conversions, estimates, paired
 * single, quantized, multiple and string loads and stores, reservations,
 * the FPSCR and the system's registers, hardware registers at known and at
 * unknown addresses, the gather pipe, short forward branches, jumps to LR
 * and CTR, system calls, routines that it changes while it runs), and saves
 * every register to a log in RAM.
 *
 *    regfuzz <out.dol> [seed] [faults] [cached]
 *    regfuzz -c <ram a> <ram b>
 *
 * With faults, there are loads and stores that have no translation too, which
 * is for a core whose MMU is on, some of which the handler maps a page for and
 * runs again; the pages, their page table and its bits are compared too.
 * There are calls to code in such pages, which come and go and change. A
 * handler saves all registers at each of them, at each trap and at each
 * instruction that floating point is off for.
 *
 * With cached, what others than the processor read is written back first, which is for a core that
 * emulates the data cache; the page table is not, as the processor looks there itself.
 *
 * The second form compares the logs of two runs and names the registers
 * that differ in the first case that does. regfuzz.sh runs the program on the recompiler
 * and on the interpreter and compares.
 *
 * C89, no dependencies: builds with any C compiler on Linux and Windows. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int u32;

#define LOAD_ADDRESS 0x80003100u
#define DATA_ADDRESS 0x80700000u
#define LOG_ADDRESS 0x80800000u
#define MARKER 0x600df00du
#define CASES 500u

/* what a case saves: r0-r29, CR, XER, CTR, LR, then both halves of each
 * paired single */
#define LOG_FPRS 0x90u
#define LOG_SIZE 0x290u

/* The data, by offset from r31. What one kind of store writes is only read
 * back as that kind, so no floating point case starts from arbitrary bits. */
#define INTS 0x0000u    /* integer loads and stores, 4 KiB */
#define DOUBLES 0x1000u /* lfd, stfd */
#define SINGLES 0x1400u /* lfs, stfs, psq_l and psq_st as singles */
#define QUANTS 0x1800u  /* psq_l and psq_st, quantized */
#define SPILL 0x1c00u   /* stmw and lmw */
#define ADDRS 0x1e00u   /* hardware register addresses */
#define GPRS 0x2000u    /* what the cases load: 16 sets of r0-r29 */
#define FPRS 0x2800u    /* and of f0-f31, as doubles: 4 sets */
#define TIES 0x2c00u    /* operands of the additions in tie(): 64 of 3 pairs of singles */
#define PTES 0x3200u    /* by page: where its entry is, both its words, and what to do */
#define DATA_SIZE 0x3a00u

/* What the handler of the exceptions saves for each: r0-r31, the vector, SRR0, SRR1, CR, XER, CTR,
 * LR, DAR, DSISR, then f0-f31 as doubles */
#define TRACE_ADDRESS 0x80900000u
#define TRACE_ENTRY 0x1a8u
#define TRACE_SPRS 0x80u
#define TRACE_FPRS 0xa8u
#define TRACES 7000u

/* The handlers' own words, in low memory */
#define SAVED_R1 0x60u
#define SAVED_R2 0x64u
#define SAVED_CR 0x68u
#define SYSCALL_MSR 0x74u /* and SRR0 and SRR1 */
#define TRACE_NEXT 0x6cu
#define SAVED_DEC_R1 0x70u

#define FAULTS 0x30000000u /* nothing is mapped here where the MMU is on */

/* The segment that a page table maps, once the handler has put a page's entry there: 32 pages of
 * integers, 16 of singles and 16 of doubles, over half as many frames, and 33 of code, over 16 */
#define PAGED 0x20000000u
#define PAGES 97u
#define CODE_PAGES 64u /* the first */
#define PAGE_SIZE 0x1000u
#define FRAMES 48u
#define CODE_FRAMES 32u
#define FRAMES_ADDRESS 0x80790000u
#define TABLE_ADDRESS 0x807c0000u
#define VSID 0x2a0c5u

#define TICKS 100u         /* from one interrupt of the decrementer to the next */

#define MMIO_REVISION 0xcc00302cu /* reads as a constant */
#define MMIO_VOLUME 0xcc006c04u   /* keeps what is written */
#define GATHER_PIPE 0xcc008000u

static u32 code[0x80000];
static u32 ncode;
static u32 data[DATA_SIZE / 4u];
static u32 frames[FRAMES * PAGE_SIZE / 4u];
static u32 state;
static int faults; /* loads and stores that have no translation as well */
static int cached; /* for a core whose data cache is on: what others read is written back */

static u32 rnd(u32 n)
{
   state ^= state << 13;
   state ^= state >> 17;
   state ^= state << 5;
   return (state >> 3) % n;
}

static u32 rnd32(void)
{
   u32 hi = rnd(0x10000u);
   return (hi << 16) | rnd(0x10000u);
}

static void emit(u32 insn)
{
   if (ncode < sizeof(code) / sizeof(code[0]))
      code[ncode++] = insn;
   else
   {
      fprintf(stderr, "regfuzz: program too long\n");
      exit(1);
   }
}

static u32 d_form(u32 op, u32 rt, u32 ra, u32 imm)
{
   return (op << 26) | (rt << 21) | (ra << 16) | (imm & 0xffffu);
}

static u32 x_form(u32 op, u32 rt, u32 ra, u32 rb, u32 xo, u32 rc)
{
   return (op << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc;
}

static u32 a_form(u32 op, u32 d, u32 a, u32 b, u32 c, u32 xo)
{
   return (op << 26) | (d << 21) | (a << 16) | (b << 11) | (c << 6) | (xo << 1);
}

static u32 spr_field(u32 spr)
{
   return ((spr & 0x1fu) << 16) | ((spr >> 5) << 11);
}

static void mtspr(u32 spr, u32 rs)
{
   emit((31u << 26) | (rs << 21) | spr_field(spr) | (467u << 1));
}

static void mfspr(u32 rd, u32 spr)
{
   emit((31u << 26) | (rd << 21) | spr_field(spr) | (339u << 1));
}

static void li32(u32 rd, u32 v)
{
   emit(d_form(15, rd, 0, v >> 16)); /* lis */
   emit(d_form(24, rd, rd, v));      /* ori */
}

#define XER 1u
#define LR 8u
#define DEC 22u
#define SDR1 25u
#define CTR 9u
#define GQR0 912u
#define HID2 920u

/* r30 (the log) and r31 (the data) are the program's own */
static u32 gpr(void) { return rnd(30); }
static u32 base(void) { return 1u + rnd(28); }
static u32 fpr(void) { return rnd(32); }

static u32 gpr_but(u32 a, u32 b)
{
   u32 r;
   do
      r = gpr();
   while (r == a || r == b);
   return r;
}

/* a condition bit that is not a field's SO: the recompiler sets SO from the
 * sign of a result, not from XER, and no program here looks at it */
static u32 crbit(void)
{
   const u32 bit = rnd(24);
   return bit + bit / 3u;
}

/* the condition register into r, without its SO bits; t is overwritten */
static void read_cr(u32 r, u32 t)
{
   li32(t, 0xeeeeeeeeu);
   emit((31u << 26) | (r << 21) | (19u << 1));   /* mfcr */
   emit(x_form(31, r, r, t, 28, 0));             /* and */
}

/* rlwinm r, r, 0, 20, 28: an index within the integers */
static void index_into_ints(u32 r)
{
   emit((21u << 26) | (r << 21) | (r << 16) | (20u << 6) | (28u << 1));
}

/* Operands are drawn one by one into variables: C leaves the order of a
 * call's arguments open, and a seed is to mean one program everywhere. */
static void integer(void)
{
   static const u32 xo_arith[]  = {266, 10, 138, 40, 8, 136, 235, 75, 11, 459, 491};
   static const u32 xo_unary[]  = {202, 234, 200, 232, 104};
   static const u32 xo_logic[]  = {28, 60, 444, 412, 124, 476, 316, 284, 24, 536, 792};
   static const u32 xo_extend[] = {954, 922, 26};
   static const u32 op_imm[]    = {14, 15, 12, 13, 8, 7, 24, 25, 26, 27, 28, 29};
   const u32 kind = rnd(8);
   const u32 d    = gpr();
   const u32 a    = gpr();
   const u32 b    = gpr();
   const u32 rc   = rnd(2);
   const u32 x    = rnd(0x10000);

   switch (kind)
   {
   case 0:
   case 1: emit(d_form(op_imm[rnd(12)], d, a, x)); break;
   case 2: emit(x_form(31, d, a, b, xo_arith[x % 11u], rc)); break;
   case 3: emit(x_form(31, d, a, 0, xo_unary[x % 5u], rc)); break;
   case 4: emit(x_form(31, d, a, b, xo_logic[x % 11u], rc)); break;
   case 5: emit(x_form(31, d, a, 0, xo_extend[x % 3u], rc)); break;
   case 6: emit(x_form(31, d, a, x % 32u, 824, rc)); break; /* srawi */
   default:
   {
      /* rlwimi, rlwinm, rlwnm; the last takes its shift from a register */
      static const u32 op[] = {20, 21, 23};
      const u32 which = rnd(3);
      emit((op[which] << 26) | (d << 21) | (a << 16) | ((which == 2 ? b : x % 32u) << 11) |
           (((x >> 5) % 32u) << 6) | (((x >> 10) % 32u) << 1) | rc);
      break;
   }
   }
}

/* Those that set the overflow, some of whose results are not defined but the same on both. Its
 * copy in CR0 is left out by read_cr, and XER is read or moved to a field at times. */
static void overflow(void)
{
   static const u32 two[]    = {778, 522, 650, 1003, 971, 747, 552, 520, 648};
   static const u32 single[] = {746, 714, 616, 744, 712};
   const u32 x = rnd(0x100);
   if (x & 3u)
      emit(x_form(31, gpr(), gpr(), gpr(), two[rnd(9)], x >> 7));
   else
      emit(x_form(31, gpr(), gpr(), 0, single[rnd(5)], x >> 7));
   if ((x & 0x1cu) == 0)
      mfspr(gpr(), XER);
   else if ((x & 0x1cu) == 4u)
      emit(x_form(31, rnd(8) << 2, 0, 0, 512, 0)); /* mcrxr */
}

/* blr and bctr, over an instruction, on a bit or on the count at times */
static void jump(void)
{
   const u32 a      = base();
   const u32 x      = rnd(0x100);
   const u32 by_ctr = x & 1u;
   u32 bo           = 20u;
   if (x & 2u)
      bo = x & 4u ? 12u : 4u;
   else if (!by_ctr && (x & 8u))
      bo = x & 4u ? 16u : 18u; /* CTR less 1, not 0 or 0 */
   emit(0x429f0005u); /* bcl 20,31,$+4 */
   mfspr(a, LR);
   emit(d_form(14, a, a, 20));
   mtspr(by_ctr ? CTR : LR, a);
   emit((19u << 26) | (bo << 21) | (crbit() << 16) | ((by_ctr ? 528u : 16u) << 1) | (x >> 4 & 1u));
   integer();
}

static void condition(void)
{
   static const u32 xo_cr[] = {257, 129, 289, 225, 33, 449, 417, 193};
   const u32 kind = rnd(8);
   const u32 a    = gpr();
   const u32 b    = gpr();
   const u32 crf  = rnd(8) << 2;
   const u32 x    = rnd(0x10000);

   switch (kind)
   {
   case 0: emit(x_form(31, crf, a, b, 0, 0)); break;                      /* cmpw */
   case 1: emit(x_form(31, crf, a, b, 32, 0)); break;                     /* cmplw */
   case 2: emit(d_form(10u + rnd(2), crf, a, x)); break;                  /* cmpwi, cmplwi */
   case 3:
   {
      const u32 bit_a = crbit();
      const u32 bit_b = crbit();
      emit(x_form(19, crbit(), bit_a, bit_b, xo_cr[x % 8u], 0));
      break;
   }
   case 4: emit(x_form(19, crf, (x % 8u) << 2, 0, 0, 0)); break;          /* mcrf */
   case 5: read_cr(a, gpr_but(a, a)); break;
   case 6: /* mtcrf */
      if (x & 0x300u)
         emit((31u << 26) | (a << 21) | ((x & 255u) << 12) | (144u << 1));
      else /* all of it and back, where the SO bits are known */
      {
         emit((31u << 26) | (a << 21) | (255u << 12) | (144u << 1));
         emit((31u << 26) | (b << 21) | (19u << 1));
      }
      break;
   default:
      if (x & 1u)
         mfspr(a, (x & 2u) ? XER : CTR);
      else
         mtspr(CTR, a);
      break;
   }
}

static void memory(void)
{
   static const u32 op_load[]   = {32, 34, 40, 42};
   static const u32 op_store[]  = {36, 38, 44};
   static const u32 xo_load[]   = {23, 87, 279, 343, 534, 790};
   static const u32 xo_store[]  = {151, 215, 407, 662, 918};
   static const u32 xo_update[] = {55, 119, 311, 375, 183, 247, 439};
   const u32 kind = rnd(7);
   const u32 a    = base();
   const u32 b    = gpr_but(a, a);
   const u32 c    = gpr_but(a, b);
   const u32 x    = rnd(0x10000);
   const u32 word = (x % 0x3f0u) * 4u;

   switch (kind)
   {
   case 0: emit(d_form(op_load[rnd(4)], b, 31, INTS + word)); break;
   case 1: emit(d_form(op_store[rnd(3)], b, 31, INTS + word)); break;
   case 2:
      index_into_ints(a);
      emit(x_form(31, (x & 1u) ? a : b, 31, a, xo_load[rnd(6)], 0));
      break;
   case 3:
      index_into_ints(a);
      emit(x_form(31, (x & 1u) ? a : b, 31, a, xo_store[rnd(5)], 0));
      break;
   case 4: /* the update forms, whose address register is another one */
      emit(d_form(14, a, 31, INTS + 0x100u + (x % 0x300u) * 4u));
      if (rnd(2))
      {
         const u32 op = rnd(2) ? op_load[rnd(4)] : op_store[rnd(3)];
         emit(d_form(op + 1u, b, a, (rnd(32) - 16u) * 4u));
      }
      else
      {
         emit(d_form(14, c, 0, rnd(32) * 4u));
         emit(x_form(31, b, a, c, xo_update[rnd(7)], 0));
      }
      break;
   case 5: /* dcbz */
      index_into_ints(a);
      emit(x_form(31, 0, 31, a, 1014, 0));
      break;
   default: /* stmw, something else, and the same registers back */
   {
      const u32 first = a + 1u + x % (29u - a);
      emit(d_form(47, first, 31, SPILL));
      if (rnd(2))
         integer();
      emit(d_form(14, a, 31, SPILL - 0x40u));
      emit(d_form(46, first, a, 0x40));
      break;
   }
   }
}

static void index_into(u32 r, u32 offset) { emit(d_form(14, r, 0, offset)); }

/* lwarx and stwcx., to one address or to two, and what does nothing to memory here */
static void reserve_and_cache(void)
{
   static const u32 cache[] = {54, 86, 246, 278, 598, 854};
   const u32 a = base();
   const u32 b = gpr_but(a, a);
   if (rnd(3) == 0)
   {
      index_into(a, INTS + rnd(0x400) * 4u);
      emit(x_form(31, 0, 31, a, cache[rnd(4)], 0));
      emit(x_form(31, 0, 0, 0, cache[4u + rnd(2)], 0)); /* sync, eieio */
      return;
   }
   index_into(a, INTS + rnd(0x400) * 4u);
   emit(x_form(31, b, 31, a, 20, 0));
   if (rnd(2))
      integer();
   if (rnd(4) == 0)
   {
      emit((17u << 26) | 2u); /* rfi clears the reservation, or not: the same on both */
      /* the MSR, SRR0 or SRR1 its handler had */
      li32(a, 0x80000000u + SYSCALL_MSR + rnd(3) * 4u);
      emit(d_form(32, gpr(), a, 0));
   }
   index_into(a, INTS + rnd(0x400) * 4u);
   emit(x_form(31, gpr(), 31, a, 150, 1));
   if (rnd(4) == 0) /* a second has no reservation */
      emit(x_form(31, gpr(), 31, a, 150, 1));
}

/* The string instructions, over registers that often hold what the recompiler knows. r30 and r31
 * stay as they are, so none goes on at r0. */
static void string(void)
{
   const u32 kind  = rnd(4);
   const u32 count = 1u + rnd(32);
   const u32 regs  = (count + 3u) / 4u;
   const u32 first = rnd(31u - regs);
   const u32 a     = base();
   const u32 known = rnd(3) ? regs : rnd(regs + 1u);
   const u32 at    = rnd(0x100);
   u32 i;

   for (i = 0; i < known; i++)
      emit(d_form(14, first + i, 0, rnd(0x10000)));
   emit(d_form(14, a, 31, SPILL + at));
   if (kind < 2) /* lswi, stswi */
      emit(x_form(31, first, a, count % 32u, kind ? 725 : 597, 0));
   else /* lswx, stswx: none too */
   {
      const u32 b = gpr_but(a, a);
      const u32 n = rnd(4) ? count : 0;
      emit(d_form(14, b, 0, n));
      mtspr(XER, b);
      emit(d_form(14, b, 0, 4));
      emit(x_form(31, first, a, b, kind == 2 ? 533 : 661, 0));
   }
   /* and they get another value, which leaves the one before to the string alone */
   if (rnd(2))
      emit(d_form(14, first + rnd(regs), 0, rnd(0x10000)));
}

/* hardware registers: at an address the block sets, so known when it is
 * compiled, or one it loads, so not */
static void hardware(void)
{
   const u32 kind = rnd(7);
   const u32 a    = base();
   const u32 b    = gpr_but(a, a);
   const u32 c    = gpr();

   switch (kind)
   {
   case 0:
      li32(a, MMIO_REVISION);
      emit(d_form(32, b, a, 0));
      break;
   case 1:
      emit(d_form(32, a, 31, ADDRS));
      emit(d_form(32, b, a, 0));
      break;
   case 2:
      li32(a, MMIO_VOLUME);
      emit(d_form(36, b, a, 0));
      emit(d_form(32, c, a, 0));
      break;
   case 3:
      emit(d_form(32, a, 31, ADDRS + 4u));
      emit(d_form(36, b, a, 0));
      emit(d_form(32, c, a, 0));
      break;
   case 4: /* swapped before the store */
      li32(a, MMIO_VOLUME);
      emit(x_form(31, b, 0, a, 662, 0)); /* stwbrx */
      emit(x_form(31, c, 0, a, 534, 0)); /* lwbrx */
      break;
   case 5:
      emit(d_form(14, b, 0, 0));
      li32(a, GATHER_PIPE);
      emit(d_form(36, b, a, 0));
      break;
   default:
      emit(d_form(14, b, 0, 0));
      emit(d_form(32, a, 31, ADDRS + 8u));
      emit(d_form(38, b, a, 0));
      break;
   }
}

/* ps_merge00 d, d, b: what a double result leaves in ps1 is not defined */
static void define_ps1(u32 d, u32 b)
{
   emit(x_form(4, d, d, b, 528, 0));
}

static void floating(void)
{
   static const u32 xo_merge[] = {528, 560, 592, 624};
   static const u32 xo_move[]  = {72, 40, 264, 136};
   static const u32 ops[]      = {63, 59, 4};
   const u32 kind = rnd(9);
   const u32 op   = ops[rnd(3)];
   const u32 d    = fpr();
   const u32 a    = fpr();
   const u32 b    = fpr();
   const u32 c    = fpr();
   const u32 x    = rnd(0x100);

   switch (kind)
   {
   case 0: emit(a_form(op, d, a, b, 0, 20u + x % 2u)); break;             /* sub, add */
   case 1: emit(a_form(op, d, a, 0, c, 25)); break;                       /* mul */
   case 2: emit(a_form(op, d, a, b, c, 28u + x % 4u)); break;             /* madd and so on */
   case 3: emit(x_form((x & 4u) ? 63 : 4, d, 0, b, xo_move[x % 4u], 0)); break;
   case 4: emit(x_form(4, d, a, b, xo_merge[x % 4u], 0)); break;
   case 5: emit(a_form(4, d, a, b, c, 10u + x % 6u)); break;              /* sums, muls, madds */
   case 6: emit(a_form((x & 1u) ? 63 : 4, d, a, b, c, 23)); break;        /* sel */
   case 7: emit(x_form(63, d, 0, b, 12, 0)); break;                       /* frsp */
   default: emit(x_form(63, (d & 7u) << 2, a, b, (x & 1u) * 32u, 0)); return; /* fcmpu, fcmpo */
   }
   if (code[ncode - 1] >> 26 == 63)
      define_ps1(d, a);
}

/* A multiplication and addition whose result is next to the middle of two singles, closer than a
 * double tells: which of them it is has to come from what the double leaves out. */
static void tie(void)
{
   static const u32 ops[] = {28, 29, 30, 31, 14, 15};
   const u32 f    = rnd(28);
   const u32 a    = base();
   const u32 x    = rnd(0x100);
   const u32 op   = x & 1u ? 4u : 59u;
   const u32 form = ops[rnd(op == 4u ? 6 : 4)];

   emit(d_form(14, a, 31, TIES + rnd(64) * 24u));
   emit(d_form(56, f + 1u, a, 0));
   emit(d_form(56, f + 2u, a, 8));
   emit(d_form(56, f + 3u, a, 16));
   if (x & 2u) /* another block, which does not know that they are singles */
      emit((17u << 26) | 2u);
   /* half the time over one of the operands */
   emit(a_form(op, x & 4u ? f + 1u + (x >> 3) % 3u : f, f + 1u, f + 3u, f + 2u, form));
}

/* fres, ps_res, frsqrte and ps_rsqrte, of numbers that are not 0, and for the roots above it: no
 * NaN comes of them */
static void estimate(void)
{
   const u32 f    = fpr();
   const u32 d    = fpr();
   const u32 a    = base();
   const u32 x    = rnd(0x100);
   const u32 root = x & 1u;
   const u32 pair = x & 2u;

   emit(d_form(14, a, 31, TIES + rnd(64) * 24u));
   emit(d_form(56, f, a, (x >> 2) % 3u * 8u));
   if (root)
      emit(x_form(4, f, 0, f, 264, 0)); /* ps_abs */
   emit(a_form(pair ? 4 : root ? 63 : 59, d, 0, f, 0, root ? 26 : 24));
   if (root && !pair)
      define_ps1(d, f);
}

/* fdiv, fdivs and ps_div by numbers that are not 0 */
static void divide(void)
{
   static const u32 ops[] = {63, 59, 4};
   const u32 op = ops[rnd(3)];
   const u32 b  = fpr();
   const u32 d  = fpr();
   const u32 a  = base();
   emit(d_form(14, a, 31, TIES + rnd(64) * 24u));
   emit(d_form(56, b, a, rnd(3) * 8u));
   emit(a_form(op, d, fpr(), b, 0, 18));
   if (op == 63)
      define_ps1(d, b);
}

/* fctiw and fctiwz, whose result is stored by its lower half, and is no number for the rest */
static void convert(void)
{
   const u32 f = fpr();
   const u32 a = base();
   if (rnd(2)) /* from a single, or it is what the register has */
      emit(d_form(48, f, 31, SINGLES + rnd(0x100) * 4u));
   emit(x_form(63, f, 0, f, 14u + rnd(2), 0));
   if (rnd(2))
      emit((17u << 26) | 2u);
   index_into(a, INTS + rnd(0x400) * 4u);
   emit(x_form(31, f, 31, a, 983, 0)); /* stfiwx */
   emit(d_form(48, f, 31, SINGLES + rnd(0x100) * 4u));
}

/* Another rounding for the next few, by each of the instructions that set it, and back */
static void rounding(void)
{
   const u32 mode = 1u + rnd(3);
   u32 i;
   if (rnd(2))
      emit((63u << 26) | (7u << 23) | (mode << 12) | (134u << 1)); /* mtfsfi */
   else
      emit((63u << 26) | ((mode & 1u ? 31u : 30u) << 21) | (38u << 1)); /* mtfsb1 */
   for (i = 1u + rnd(3); i; i--)
   {
      const u32 kind = rnd(6);
      if (kind == 0)
         tie();
      else if (kind == 1)
         divide();
      else if (kind == 2)
         convert();
      else if (kind == 3)
         emit(x_form(63, 1, 0, 1, 12, 0)); /* frsp */
      else
      {
         const u32 d = fpr();
         const u32 b = fpr();
         emit(a_form(rnd(2) ? 59 : 4, d, fpr(), b, 0, 20u + rnd(2)));
      }
   }
   if (rnd(2))
      emit((63u << 26) | (7u << 23) | (134u << 1));
   else
   {
      emit((63u << 26) | (31u << 21) | (70u << 1)); /* mtfsb0 */
      emit((63u << 26) | (30u << 21) | (70u << 1));
   }
}

/* The FPSCR itself, set, changed and read a few times. The interpreter keeps in it what arithmetic
 * raises, and the recompiler does not, so all of it is set first, and no arithmetic is in between.
 * What it held goes to the integers' place in memory: as a double it is a NaN, which stays out of
 * the cases' registers. */
static void status_register(void)
{
   const u32 f   = fpr();
   const u32 end = 1u + rnd(8);
   u32 i;
   emit(d_form(50, f, 31, INTS + rnd(0x200) * 8u));
   emit((63u << 26) | (255u << 17) | (f << 11) | (711u << 1)); /* mtfsf */
   for (i = 0; i < end; i++)
   {
      const u32 kind = rnd(7);
      const u32 rc   = rnd(4) == 0;
      if (kind == 0)
      {
         emit(d_form(50, f, 31, INTS + rnd(0x200) * 8u));
         emit((63u << 26) | (rnd(256) << 17) | (f << 11) | (711u << 1) | rc);
      }
      else if (kind == 1)
         emit((63u << 26) | (rnd(8) << 23) | (rnd(16) << 12) | (134u << 1) | rc); /* mtfsfi */
      else if (kind == 2)
         emit((63u << 26) | (rnd(32) << 21) | (38u << 1) | rc); /* mtfsb1 */
      else if (kind == 3)
         emit((63u << 26) | (rnd(32) << 21) | (70u << 1) | rc); /* mtfsb0 */
      else if (kind == 4)
         emit((63u << 26) | (rnd(8) << 23) | (rnd(8) << 18) | (64u << 1)); /* mcrfs */
      else
      {
         emit((63u << 26) | (f << 21) | (583u << 1) | rc); /* mffs */
         emit(d_form(54, f, 31, INTS + rnd(0x200) * 8u));
      }
   }
   emit((63u << 26) | (f << 21) | (583u << 1));
   emit(d_form(54, f, 31, INTS + rnd(0x200) * 8u));
   emit(d_form(50, f, 31, DOUBLES + rnd(0x80) * 8u));
   /* nothing enabled, and to the nearest */
   emit((63u << 26) | (6u << 23) | (134u << 1));
   emit((63u << 26) | (7u << 23) | (134u << 1));
}

/* Registers of the system's that hold what they are given: the segments that no address here is of,
 * SPRG0-3, DAR and DSISR. And the time base, whose value is not for keeping. */
static void system_registers(void)
{
   static const u32 sprs[] = {272, 273, 274, 275, 18, 19};
   const u32 kind = rnd(6);
   const u32 sr   = 4u + rnd(4);
   const u32 r    = gpr();
   const u32 b    = gpr_but(r, r);
   if (kind == 0)
   {
      emit(x_form(31, r, sr, 0, 210, 0)); /* mtsr */
      emit(x_form(31, gpr(), sr, 0, 595, 0)); /* mfsr */
   }
   else if (kind == 1)
   {
      emit(d_form(15, b, 0, (sr << 12) | rnd(0x1000)));
      emit(x_form(31, r, 0, b, 242, 0)); /* mtsrin */
      emit(d_form(15, b, 0, (sr << 12) | rnd(0x1000)));
      emit(x_form(31, gpr(), 0, b, 659, 0)); /* mfsrin */
   }
   else if (kind == 2)
   {
      emit((31u << 26) | (r << 21) | spr_field(268u + rnd(2)) | (371u << 1)); /* mftb, mftbu */
      emit(d_form(14, r, 0, rnd(0x10000)));
   }
   else
   {
      const u32 spr = sprs[rnd(6)];
      mtspr(spr, r);
      if (rnd(2))
         integer();
      mfspr(gpr(), spr);
   }
}

/* Routines that the cases call and change while they run. Their size is not that of a cache line,
 * so one starts in the line where another ends. */
#define ROUTINES 16u
#define ROUTINE_SIZE 11u /* instructions */

/* An instruction for a place in a routine: integer, a branch on in it, a return, and at its end a
 * return or a branch to a later one, whose block may then have this code as well */
static u32 routine_word(u32 routine, u32 at)
{
   const u32 kind  = rnd(12);
   const u32 left  = ROUTINE_SIZE - at;
   const u32 saved = ncode;
   u32 word;
   if (at == ROUTINE_SIZE - 1u)
   {
      if (kind < 6 && routine + 1u < ROUTINES)
         return (18u << 26) | (1u + rnd(ROUTINES - routine - 1u) * ROUTINE_SIZE) * 4u;
      return 0x4e800020u; /* blr */
   }
   if (kind == 0)
      return (18u << 26) | (1u + rnd(left - 1u)) * 4u;
   if (kind == 1)
   {
      const u32 bo  = rnd(2) ? 12u : 4u;
      const u32 bit = crbit();
      return (16u << 26) | (bo << 21) | (bit << 16) | (1u + rnd(left - 1u)) * 4u;
   }
   if (kind == 2)
      return 0x4e800020u;
   integer();
   word  = code[saved];
   ncode = saved;
   return word;
}

/* The first of the program: a branch over the routines, and they */
static void routines(void)
{
   u32 i;
   emit((18u << 26) | (1u + ROUTINES * ROUTINE_SIZE) * 4u);
   for (i = 0; i < ROUTINES * ROUTINE_SIZE; i++)
      emit(routine_word(i / ROUTINE_SIZE, i % ROUTINE_SIZE));
}

static u32 address_of(u32 word) { return LOAD_ADDRESS + word * 4u; }

static void call(u32 routine)
{
   const u32 to = 1u + routine * ROUTINE_SIZE;
   if (rnd(4))
      emit((18u << 26) | (((to - ncode) * 4u) & 0x03fffffcu) | 1u); /* bl */
   else
   {
      const u32 a = base();
      li32(a, address_of(to));
      mtspr(CTR, a);
      emit((19u << 26) | (20u << 21) | (528u << 1) | 1u); /* bctrl */
   }
}

/* A cache instruction on lines around the address in b, in the loop that games have */
static void line_loop(u32 b, u32 xo, u32 before, u32 lines)
{
   const u32 count = gpr_but(b, b);
   emit(d_form(14, count, 0, lines));
   mtspr(CTR, count);
   emit(d_form(14, b, b, 0u - before * 32u));
   emit(x_form(31, 0, 0, b, xo, 0));
   emit(d_form(14, b, b, 32));
   emit(0x4200fff8); /* bdnz */
   emit(d_form(14, b, b, (before - lines) * 32u));
}

/* what was written to the address in b is code from here on */
static void sync_code(u32 b)
{
   const u32 kind   = rnd(5);
   const u32 before = rnd(4);
   const u32 past   = before + 1u + rnd(140);
   /* with the cache on, dcbst and dcbf need a translation, which the last page has none after */
   if (kind == 0)
      line_loop(b, rnd(2) ? 54u : 86u, before, cached ? before + 1u : past);
   else if (kind < 3)
      emit(x_form(31, 0, 0, b, 54, 0)); /* dcbst */
   if (kind < 3)
      emit(x_form(31, 0, 0, 0, 598, 0)); /* sync */
   if (cached && kind >= 3)
      emit(x_form(31, 0, 0, b, 54, 0));
   if (rnd(2))
      line_loop(b, 982, before, past); /* icbi */
   else
      emit(x_form(31, 0, 0, b, 982, 0));
   emit((19u << 26) | (150u << 1)); /* isync */
}

/* Changes a routine that has run or not, calls it or one that may branch to it, and changes it back
 * at times. Or changes what comes next here. */
static void change_code(void)
{
   const u32 a       = base();
   const u32 b       = 1u + (a + rnd(27)) % 28u;
   const u32 routine = rnd(ROUTINES);
   const u32 at      = rnd(ROUTINE_SIZE);
   const u32 where   = address_of(1u + routine * ROUTINE_SIZE + at);
   const u32 back    = rnd(2);

   if (rnd(4) == 0)
   {
      const u32 word = routine_word(ROUTINES, ROUTINE_SIZE - 2u);
      const u32 from = ncode;
      if (word >> 26 == 16 || word >> 26 == 18 || word >> 26 == 19)
         return;
      li32(a, word);
      li32(b, 0);
      emit(d_form(36, a, b, 0));
      sync_code(b);
      if (rnd(2))
         integer();
      code[from + 2u] |= address_of(ncode) >> 16;
      code[from + 3u] |= address_of(ncode) & 0xffffu;
      integer();
      return;
   }
   if (rnd(2))
      call(routine);
   li32(b, where);
   if (back)
   {
      emit(d_form(32, a, b, 0));
      mtspr(272, a); /* SPRG0: no routine has it */
   }
   li32(a, routine_word(routine, at));
   emit(d_form(36, a, b, 0));
   sync_code(b);
   call(rnd(2) ? routine : rnd(routine + 1u));
   if (back)
   {
      mfspr(a, 272);
      li32(b, where);
      emit(d_form(36, a, b, 0));
      sync_code(b);
      call(routine);
   }
}

/* A store to the integers where they are not cached, at an address that the recompiler knows or
 * not: one of a byte or a halfword writes more of the register too */
static void uncached(void)
{
   static const u32 d_forms[] = {36, 38, 44};
   static const u32 x_forms[] = {151, 215, 407, 662, 918};
   const u32 a      = base();
   const u32 b      = gpr_but(a, a);
   const u32 offset = rnd(0x800);
   const u32 update = rnd(2);
   li32(a, (DATA_ADDRESS + 0x40000000u) + INTS + rnd(0x7f0));
   if (rnd(2))
   {
      emit(d_form(36, a, 31, ADDRS + 16u));
      emit(d_form(32, a, 31, ADDRS + 16u));
   }
   if (rnd(4) == 0)
   {
      /* stswi, which writes only what it stores */
      const u32 count = 1u + rnd(32);
      emit(x_form(31, rnd(31u - (count + 3u) / 4u), a, count & 31u, 725, 0));
   }
   else if (rnd(2))
      emit(d_form(d_forms[rnd(3)] + update, gpr_but(a, a), a, offset));
   else
   {
      const u32 xo = x_forms[rnd(5)];
      emit(d_form(14, b, 0, offset));
      emit(x_form(31, gpr_but(a, b), a, b, xo + (xo < 500 ? update * 32u : 0), 0));
   }
}

/* tw, twi: the handler goes on at the next */
static void trap(void)
{
   const u32 to = rnd(32);
   const u32 a  = gpr();
   if (rnd(2))
      emit(x_form(31, to, a, gpr(), 4, 0));
   else
      emit(d_form(3, to, a, rnd(0x10000)));
}

/* Without floating point, until the first instruction of it: the handler enables it, and the
 * instruction runs again. */
static void float_unavailable(void)
{
   const u32 r = gpr();
   u32 i;
   emit((31u << 26) | (r << 21) | (83u << 1)); /* mfmsr */
   emit((21u << 26) | (r << 21) | (r << 16) | (19u << 6) | (17u << 1)); /* rlwinm: less FP */
   emit((31u << 26) | (r << 21) | (146u << 1)); /* mtmsr */
   for (i = rnd(4); i; i--)
      integer();
   if (rnd(2))
      floating();
}

/* A GQR is given what it has, after which the recompiler does not know it */
static void rewrite_gqr(u32 gqr, u32 r)
{
   mfspr(r, GQR0 + gqr);
   mtspr(GQR0 + gqr, r);
}

/* A load or a store that the MMU has no translation for, at an address that the recompiler knows or
 * not. Neither the registers nor the one to update may change. */
static void fault(void)
{
   static const u32 d_forms[] = {32, 34, 40, 42, 36, 38, 44, 48, 50, 52, 54};
   static const u32 x_forms[] = {23, 87, 279, 343, 151, 215, 407, 535, 599, 663, 727};
   static const u32 others[]  = {983, 534, 790, 662, 918, 20, 1014};
   const u32 a      = base();
   const u32 b      = gpr_but(a, a);
   const u32 d      = gpr_but(a, b);
   const u32 kind   = rnd(6);
   const u32 update = rnd(2);
   const u32 offset = rnd(0x100) * 8u;
   u32 op;

   if (rnd(2))
      integer();
   if (rnd(2))
      li32(a, FAULTS + rnd(0x1000) * 8u);
   else
      emit(d_form(32, a, 31, ADDRS + 12u));
   emit(d_form(14, b, 0, offset));
   switch (kind)
   {
   case 0:
   case 1:
      op = d_forms[rnd(11)] + update;
      emit(d_form(op, d, a, offset));
      break;
   case 2:
   case 3:
      op = x_forms[rnd(11)] + update * 32u;
      emit(x_form(31, d, a, b, op, 0));
      break;
   case 4:
      op = others[rnd(7)];
      emit(x_form(31, op == 1014u ? 0 : d, a, b, op, 0));
      break;
   default:
   {
      const u32 store   = rnd(2);
      const u32 one     = rnd(2);
      const u32 gqr     = rnd(5);
      const u32 indexed = rnd(2);
      if (rnd(2))
         rewrite_gqr(gqr, d);
      if (indexed)
         emit((4u << 26) | (d << 21) | (a << 16) | (b << 11) | (one << 10) | (gqr << 7) |
              ((6u + store + update * 32u) << 1));
      else
         emit(d_form(56u + store * 4u + update, d, a, (one << 15) | (gqr << 12) | offset));
      break;
   }
   }
}

/* The frame of a page, or any other for what it holds */
static u32 frame_of(u32 page)
{
   if (page < 32)
      return page & 15u;
   if (page >= CODE_PAGES)
      return CODE_FRAMES + (page & 15u);
   return 16u + (page - 32u) / 16u * 8u + (page & 7u);
}

static u32 any_frame(u32 page)
{
   if (page >= CODE_PAGES)
      return CODE_FRAMES + rnd(16);
   return page < 32 ? rnd(16) : 16u + (page - 32u) / 16u * 8u + rnd(8);
}

/* The second word of a page's entry, neither referenced nor changed. One page in eight is not
 * cached, but for those of code. */
static u32 pte_low(u32 page, u32 frame)
{
   return (FRAMES_ADDRESS & 0x01ffffffu) + frame * PAGE_SIZE +
          (page < CODE_PAGES && (page & 7u) == 7u ? 0x2au : 0x12u);
}

static void fill_page_table(void)
{
   u32 page;
   for (page = 0; page < PAGES; page++)
   {
      u32 *const at       = &data[PTES / 4u + page * 4u];
      const u32 secondary = rnd(3) == 0;
      const u32 hash      = (VSID ^ page) ^ (secondary ? 0x3ffu : 0u);
      /* each page has a place of its own in its group */
      at[0] = (TABLE_ADDRESS & 0x01ffffffu) + (hash & 0x3ffu) * 64u + (page & 7u) * 8u;
      at[1] = 0x80000000u | (VSID << 7) | (secondary << 6);
      at[2] = pte_low(page, frame_of(page)) | (rnd(4) ? 0u : 0x180u);
      at[3] = rnd(2); /* whether the handler has a tlbie */
   }
}

static void tlbie(u32 r)
{
   emit(x_form(31, 0, 0, 0, 598, 0));
   emit(x_form(31, 0, 0, r, 306, 0));
   emit(x_form(31, 0, 0, 0, 566, 0)); /* tlbsync */
   emit(x_form(31, 0, 0, 0, 598, 0));
}

/* Takes a page away, gives it another frame, or has its entry neither referenced nor changed, and
 * at times reads what the entry was */
static void change_page(void)
{
   const u32 page  = rnd(3) ? rnd(PAGES) : CODE_PAGES + rnd(PAGES - CODE_PAGES);
   const u32 a     = base();
   const u32 b     = gpr_but(a, 0);
   const u32 c     = gpr_but(a, b);
   const u32 kind  = rnd(6);
   const u32 frame = any_frame(page);

   if (kind == 5)
   {
      emit(x_form(31, a, PAGED >> 28, 0, 595, 0)); /* the same segment again */
      emit(x_form(31, a, PAGED >> 28, 0, 210, 0));
      return;
   }
   li32(b ? b : c, 0x80000000u + data[PTES / 4u + page * 4u]);
   if (rnd(2))
      emit(d_form(32, gpr_but(a, b ? b : c), b ? b : c, 4));
   if (kind < 2)
      emit(d_form(14, a, 0, 0));
   else
      li32(a, pte_low(page, kind == 2 ? frame : frame_of(page)));
   if (kind < 4)
      emit(d_form(36, a, b ? b : c, kind < 2 ? 0 : 4));
   /* by its own address, or another's that has the same place in the TLB */
   li32(a, PAGED + page * PAGE_SIZE + rnd(PAGE_SIZE) + rnd(4) * 0x40000u);
   tlbie(a);
}

/* A place in a frame of code: routines again, and past the first 16, which end in the page, some
 * that go on in the next one by a branch, and traps. The last runs on into the next page. */
#define LAST_ROUTINE (PAGE_SIZE / 4u / ROUTINE_SIZE - 1u)
static u32 page_word(u32 at)
{
   const u32 routine = at / ROUTINE_SIZE;
   const u32 kind    = rnd(12);
   u32 word;
   if (routine >= ROUTINES && routine < LAST_ROUTINE)
   {
      if (kind == 0)
         return (18u << 26) |
                (PAGE_SIZE + rnd(ROUTINES) * ROUTINE_SIZE * 4u - at * 4u);
      if (kind == 1)
         return x_form(31, rnd(32), rnd(30), rnd(30), 4, 0); /* tw */
   }
   if (routine < LAST_ROUTINE)
      return routine_word(routine, at % ROUTINE_SIZE);
   do
      word = routine_word(routine, 0);
   while (word >> 26 == 16 || word >> 26 == 18 || word >> 26 == 19);
   return word;
}

/* Calls code in a page, of which the page or the one after it can be missing, or has other code
 * than when it last ran */
static void call_page(void)
{
   const u32 a       = base();
   const u32 page    = CODE_PAGES + rnd(PAGES - CODE_PAGES - 1u);
   const u32 kind    = rnd(4);
   const u32 routine = kind == 0 ? LAST_ROUTINE : kind == 1 ? rnd(ROUTINES) : rnd(LAST_ROUTINE);
   li32(a, PAGED + page * PAGE_SIZE + routine * ROUTINE_SIZE * 4u);
   if (rnd(2))
   {
      mtspr(CTR, a);
      emit((19u << 26) | (20u << 21) | (528u << 1) | 1u); /* bctrl */
   }
   else
   {
      mtspr(LR, a);
      emit((19u << 26) | (20u << 21) | (16u << 1) | 1u); /* blrl */
   }
}

/* Other code in a page, written where it is or where its frame is */
static void change_page_code(void)
{
   const u32 a     = base();
   const u32 b     = 1u + (a + rnd(27)) % 28u;
   const u32 at    = rnd(PAGE_SIZE / 4u);
   const u32 where = rnd(2) ? PAGED + (CODE_PAGES + rnd(PAGES - CODE_PAGES)) * PAGE_SIZE
                            : FRAMES_ADDRESS + (CODE_FRAMES + rnd(16)) * PAGE_SIZE;
   li32(b, where + at * 4u);
   li32(a, page_word(at));
   emit(d_form(36, a, b, 0));
   sync_code(b);
}

/* An address in the pages: known to the recompiler or not. Returns what is left for a displacement
 * or an index. */
static u32 page_address(u32 a, u32 address)
{
   const u32 offset = rnd(0x200) * 4u;
   li32(a, address - offset);
   if (rnd(2))
   {
      emit(d_form(36, a, 31, ADDRS + 16u));
      emit(d_form(32, a, 31, ADDRS + 16u));
   }
   return offset;
}

/* One instruction of a kind on an address in the pages, near the end of one at times, so the next
 * page may be missing, or both */
static u32 pick_address(u32 first, u32 count, u32 align, u32 size)
{
   const u32 page = first + rnd(count);
   u32 offset     = rnd(PAGE_SIZE / align) * align;
   if (rnd(3) == 0 && page != first + count - 1u)
      offset = PAGE_SIZE - rnd(size / align + 1u) * align;
   if (page == first + count - 1u && offset + size > PAGE_SIZE)
      offset = PAGE_SIZE - size;
   return PAGED + page * PAGE_SIZE + offset;
}

static void paged_integer(void)
{
   static const u32 d_forms[] = {32, 34, 40, 42, 36, 38, 44};
   static const u32 x_forms[] = {23, 87, 279, 343, 151, 215, 407};
   static const u32 others[]  = {534, 790, 662, 918};
   const u32 a      = base();
   const u32 b      = gpr_but(a, a);
   const u32 d      = gpr_but(a, b);
   const u32 kind   = rnd(5);
   const u32 update = rnd(2);
   const u32 offset = page_address(a, pick_address(0, 32, 1, 4));
   if (kind < 2)
      emit(d_form(d_forms[rnd(7)] + update, d, a, offset));
   else
   {
      emit(d_form(14, b, 0, offset));
      if (kind < 4)
         emit(x_form(31, d, a, b, x_forms[rnd(7)] + update * 32u, 0));
      else
         emit(x_form(31, d, a, b, others[rnd(4)], 0));
   }
}

/* Several registers, or a line of the cache */
static void paged_many(void)
{
   const u32 kind = rnd(4);
   const u32 a    = base();
   u32 offset;
   if (kind == 0)
   {
      /* rA can be one of them */
      const u32 first = rnd(4) ? a + 1u + rnd(29u - a) : 1u + rnd(a);
      const u32 to    = pick_address(0, 32, 4, 128);
      offset = page_address(a, to);
      emit(d_form(47, first, a, offset)); /* stmw, lmw: r30 and r31 have to be the same */
      if (rnd(2))
         emit(d_form(46, first, a, offset));
   }
   else if (kind < 3)
   {
      const u32 count = 1u + rnd(32);
      const u32 regs  = (count + 3u) / 4u;
      const u32 first = rnd(31u - regs);
      u32 at          = base();
      const u32 to    = pick_address(0, 32, 1, 32);
      while (at >= first && at < first + regs)
         at = 1u + at % 28u;
      li32(at, to);
      emit(x_form(31, first, at, count & 31u, kind == 1 ? 597 : 725, 0)); /* lswi, stswi */
   }
   else
   {
      u32 page = rnd(32);
      if ((page & 7u) == 7u)
         page--;
      offset = page_address(a, PAGED + page * PAGE_SIZE + rnd(PAGE_SIZE));
      emit(d_form(14, a, a, offset));
      emit(x_form(31, 0, 0, a, 1014, 0)); /* dcbz */
   }
}

static void paged_floating(void)
{
   const u32 kind   = rnd(7);
   const u32 f      = fpr();
   const u32 a      = base();
   const u32 b      = gpr_but(a, a);
   const u32 store  = rnd(2);
   const u32 update = rnd(2);
   u32 offset;

   if (kind < 2) /* singles */
   {
      offset = page_address(a, pick_address(32, 16, 4, 4));
      if (kind == 0)
         emit(d_form(48u + store * 4u + update, f, a, offset));
      else
      {
         emit(d_form(14, b, 0, offset));
         emit(x_form(31, f, a, b, 535u + store * 128u + update * 32u, 0));
      }
   }
   else if (kind < 4)
   {
      /* doubles where they are; and anything as a double, from one place of the integers to
       * another, over two pages at times */
      const u32 to = kind == 3;
      offset = page_address(a, to ? pick_address(0, 32, 4, 8) : pick_address(48, 16, 8, 8));
      if (to)
      {
         emit(d_form(50, f, a, offset));
         offset = page_address(a, pick_address(0, 32, 4, 8));
         emit(d_form(14, b, 0, offset));
         emit(x_form(31, f, a, b, 727u + update * 32u, 0));
         emit(d_form(50, f, 31, DOUBLES + rnd(0x80) * 8u));
      }
      else
         emit(d_form(50u + store * 4u + update, f, a, offset));
      if (to || !store)
         define_ps1(f, fpr());
   }
   else if (kind == 4) /* stfiwx */
   {
      offset = page_address(a, pick_address(0, 32, 4, 4));
      emit(d_form(14, b, 0, offset));
      emit(x_form(31, f, a, b, 983, 0));
   }
   else
   {
      const u32 one = rnd(2);
      const u32 gqr = kind == 5 ? 0 : 1u + rnd(4);
      u32 to        = gqr ? pick_address(0, 32, 1, 4) : pick_address(32, 16, 4, 8);
      /* what else a store of a byte or a halfword to a page that is not cached writes is only known
       * for the integer ones */
      if (store && gqr && (to >> 12 & 7u) >= 6u)
         to -= 2u * PAGE_SIZE;
      if (store && !gqr)
      {
         emit(x_form(63, f, 0, f, 12, 0));
         define_ps1(f, f);
      }
      if (rnd(2))
         rewrite_gqr(gqr, b);
      offset = page_address(a, to);
      if (rnd(2))
         emit(d_form(56u + store * 4u + update, f, a, (one << 15) | (gqr << 12) | offset));
      else
      {
         emit(d_form(14, b, 0, offset));
         emit((4u << 26) | (f << 21) | (a << 16) | (b << 11) | (one << 10) | (gqr << 7) |
              ((6u + store + update * 32u) << 1));
      }
   }
}

static void paged(void)
{
   const u32 kind = rnd(18);
   if (kind < 4)
      paged_integer();
   else if (kind < 5)
      paged_many();
   else if (kind < 9)
      paged_floating();
   else if (kind < 12)
      change_page();
   else if (kind < 17)
      call_page();
   else
      change_page_code();
}

/* The compares of either half */
static void compare_halves(void)
{
   static const u32 xo[] = {0, 32, 64, 96};
   emit(x_form(4, rnd(8) << 2, fpr(), fpr(), xo[rnd(4)], 0));
}

/* The loads and stores of floating point that floating_memory has not: with an update, or an index,
 * or both */
static void floating_indexed(void)
{
   const u32 kind = rnd(5);
   const u32 load = rnd(2);
   const u32 f    = fpr();
   const u32 a    = base();
   const u32 b    = gpr_but(a, 0);
   const u32 slot = rnd(0x40);
   const u32 one  = rnd(2);
   const u32 gqr  = rnd(5);
   const u32 update = rnd(2);

   switch (kind)
   {
   case 0: /* lfsu, stfsu */
      emit(d_form(14, a, 31, SINGLES + 0x100u));
      emit(d_form(load ? 49 : 53, f, a, slot * 4u - 0x80u));
      break;
   case 1: /* lfsux, stfsux */
      emit(d_form(14, a, 31, SINGLES + 0x100u));
      index_into(b, slot * 4u - 0x80u);
      emit(x_form(31, f, a, b, load ? 567 : 695, 0));
      break;
   case 2: /* lfdx, lfdux, stfdx, stfdux */
      emit(d_form(14, a, 31, DOUBLES + 0x100u));
      index_into(b, slot * 8u - 0x100u);
      emit(x_form(31, f, a, b, (load ? 599u : 727u) + update * 32u, 0));
      if (load)
         define_ps1(f, fpr());
      break;
   case 3: /* psq_lu, psq_stu */
   default: /* psq_lx, psq_lux, psq_stx, psq_stux */
      if (!load && !gqr)
      {
         emit(x_form(63, f, 0, f, 12, 0)); /* frsp */
         define_ps1(f, f);
      }
      if (rnd(4) == 0)
         rewrite_gqr(gqr, a);
      emit(d_form(14, a, 31, (gqr ? QUANTS : SINGLES) + 0x100u));
      if (kind == 3)
      {
         emit(d_form(load ? 57 : 61, f, a,
                     (one << 15) | (gqr << 12) | ((slot * 4u - 0x80u) & 0xfffu)));
         break;
      }
      index_into(b, slot * 4u - 0x80u);
      emit((4u << 26) | (f << 21) | (a << 16) | (b << 11) | (one << 10) | (gqr << 7) |
           (((load ? 6u : 7u) + update * 32u) << 1));
      break;
   }
}

/* psq_st, psq_stu and psq_stx to the gather pipe, by any of GQR0-4, at an address that the block
 * sets or loads. The pipe's bytes end in the RAM that is compared. */
static void pipe_store(void)
{
   const u32 f   = fpr();
   const u32 a   = base();
   const u32 b   = gpr_but(a, 0);
   const u32 one = rnd(2);
   const u32 gqr = rnd(5);
   const u32 x   = rnd(6);
   const u32 low = x == 1 ? 8u : x == 2 ? 0x20u : 0;

   if (!gqr) /* what a store makes of a value that is no single is not defined */
   {
      emit(x_form(63, f, 0, f, 12, 0)); /* frsp */
      define_ps1(f, f);
   }
   if (x < 4)
      li32(a, GATHER_PIPE - low);
   else
      emit(d_form(32, a, 31, ADDRS + 8u));
   if (x == 2)
   {
      emit(d_form(14, b, 0, low));
      emit((4u << 26) | (f << 21) | (a << 16) | (b << 11) | (one << 10) | (gqr << 7) |
           (7u << 1));
   }
   else
      emit(d_form(x == 1 ? 61 : 60, f, a, (one << 15) | (gqr << 12) | low));
}

static void floating_memory(void)
{
   const u32 kind = rnd(10);
   const u32 f    = fpr();
   const u32 a    = base();
   const u32 slot = rnd(0x7f);
   const u32 load = rnd(2);
   const u32 one  = rnd(2) << 15;
   const u32 gqr  = (1u + rnd(4)) << 12;

   switch (kind)
   {
   case 0:
   case 1:
      emit(d_form(load ? 50 : 54, f, 31, DOUBLES + slot * 8u));
      if (load)
         define_ps1(f, fpr());
      break;
   case 2:
   case 3: emit(d_form(load ? 48 : 52, f, 31, SINGLES + slot * 4u)); break;
   case 4: /* lfsx, stfsx */
      emit(d_form(14, a, 0, SINGLES + slot * 4u));
      emit(x_form(31, f, 31, a, load ? 535 : 663, 0));
      break;
   case 5: /* lfdu, stfdu */
      emit(d_form(14, a, 31, DOUBLES));
      emit(d_form(load ? 51 : 55, f, a, slot * 8u));
      if (load)
         define_ps1(f, fpr());
      break;
   case 6: /* psq_l, psq_st as singles; their displacement has 12 bits. What the
            * store makes of a value that is no single is not defined: round it */
      if (!load)
      {
         emit(x_form(63, f, 0, f, 12, 0)); /* frsp */
         define_ps1(f, f);
      }
      emit(d_form(14, a, 31, SINGLES));
      emit(d_form(load ? 56 : 60, f, a, one | (slot * 4u)));
      break;
   default: /* the same, quantized by one of GQR1-4 */
      emit(d_form(14, a, 31, QUANTS));
      emit(d_form(load ? 56 : 60, f, a, one | gqr | (slot * 4u)));
      break;
   }
}

static void instruction(int in_branch)
{
   const u32 kind = rnd(100);
   if (faults && rnd(8) == 0)
      paged();
   else if (kind < 17)
      integer();
   else if (kind < 19)
      trap();
   else if (kind < 20)
   {
      if (faults && rnd(4))
         fault();
      else if (rnd(2))
         uncached();
      else
         float_unavailable();
   }
   else if (kind < 23)
      change_code();
   else if (kind < 24)
      status_register();
   else if (kind < 25)
      system_registers();
   else if (kind < 28)
      overflow();
   else if (kind < 30)
      jump();
   else if (kind < 31)
      reserve_and_cache();
   else if (kind < 32)
      divide();
   else if (kind < 33)
      convert();
   else if (kind < 34)
      rounding();
   else if (kind < 35)
      compare_halves();
   else if (kind < 47)
      condition();
   else if (kind < 60)
      memory();
   else if (kind < 63)
      string();
   else if (kind < 66)
      hardware();
   else if (kind < 68)
      pipe_store();
   else if (kind < 70)
      tie();
   else if (kind < 72)
      estimate();
   else if (kind < 82)
      floating();
   else if (kind < 90)
      floating_memory();
   else if (kind < 93)
      floating_indexed();
   else if (kind < 95)
      emit((17u << 26) | 2u); /* sc: ends the block */
   else if (!in_branch)
   {
      /* bc over the next few, on a condition bit, set or clear */
      const u32 at  = ncode;
      const u32 n   = 1u + rnd(4);
      const u32 bo  = rnd(2) ? 12u : 4u;
      const u32 bit = crbit();
      u32 i;
      emit(0);
      for (i = 0; i < n; i++)
         instruction(1);
      code[at] = (16u << 26) | (bo << 21) | (bit << 16) | (((ncode - at) * 4u) & 0xfffcu);
   }
   else
      integer();
}

static void one_case(void)
{
   const u32 gprs = GPRS + rnd(16) * 0x80u;
   const u32 fprs = FPRS + rnd(4) * 0x100u;
   const u32 n    = 10u + rnd(40);
   u32 i;

   for (i = 0; i < 32; i++)
      emit(d_form(50, i, 31, fprs + i * 8u));
   for (i = 0; i < 32; i++)
      emit(x_form(4, i, i, (i + 1u) & 31u, 528, 0)); /* ps_merge00 */
   for (i = 0; i < 30; i++)
      emit(d_form(32, i, 31, gprs + i * 4u));
   emit((31u << 26) | (rnd(30) << 21) | (255u << 12) | (144u << 1)); /* mtcrf */
   if (rnd(2))
      emit((17u << 26) | 2u);

   for (i = 0; i < n; i++)
      instruction(0);

   /* half the time in the same block, which then knows what is read next */
   if (rnd(2))
      emit((17u << 26) | 2u);
   for (i = 0; i < 30; i++)
      emit(d_form(36, i, 30, i * 4u));
   read_cr(4, 5);
   emit(d_form(36, 4, 30, 0x78));
   mfspr(4, XER);
   emit(d_form(36, 4, 30, 0x7c));
   mfspr(4, CTR);
   emit(d_form(36, 4, 30, 0x80));
   mfspr(4, LR);
   emit(d_form(36, 4, 30, 0x84));
   for (i = 0; i < 32; i++)
      emit(d_form(54, i, 30, LOG_FPRS + i * 8u));
   for (i = 0; i < 32; i++)
   {
      emit(x_form(4, i, i, i, 624, 0)); /* ps_merge11 */
      emit(d_form(54, i, 30, LOG_FPRS + 0x100u + i * 8u));
   }
   emit(d_form(14, 30, 30, LOG_SIZE));
   emit((17u << 26) | 2u);
}

static u32 rnd_single(void)
{
   const u32 sign     = rnd(2) << 31;
   const u32 exponent = (119u + rnd(16)) << 23; /* 2^-8 to 2^7 */
   return sign | exponent | (rnd32() & 0x7fffffu);
}

/* a double that a single holds exactly */
static void to_double(u32 single, u32 *to)
{
   const u32 exponent = ((single >> 23) & 0xffu) + 896u;
   to[0] = (single & 0x80000000u) | (exponent << 20) | ((single >> 3) & 0xfffffu);
   to[1] = single << 29;
}

static void put_double(u32 offset, u32 single) { to_double(single, &data[offset / 4u]); }

/* The operands of tie(): (1 + 2^-k) * (1 - 2^-k) is 1 but for its last bits, here times half of
 * what the last bit of the addend is worth. Or it is 1, which is a tie. */
static void put_ties(u32 *at)
{
   u32 lane;
   for (lane = 0; lane < 2; lane++)
   {
      const u32 k        = 15u + rnd(8);
      const u32 exponent = 100u + rnd(50);
      const u32 exact    = rnd(4) == 0;
      at[lane]      = rnd(2) << 31 | 127u << 23 | (exact ? 0 : 1u << (23u - k));
      at[lane + 2u] = rnd(2) << 31 | (exact ? (exponent - 24u) << 23
            : ((exponent - 24u) << 23) - (1u << (24u - k)));
      at[lane + 4u] = rnd(2) << 31 | exponent << 23 | (rnd32() & 0x7fffffu);
   }
}

static void fill_data(void)
{
   static const u32 edges[] = {0, 1, 0xffffffffu, 0x80000000u, 0x7fffffffu, 0xffff8000u};
   u32 i;
   for (i = 0; i < 0x400; i++)
      data[INTS / 4u + i] = rnd32();
   for (i = 0; i < 0x80; i++)
      put_double(DOUBLES + i * 8u, rnd_single());
   for (i = 0; i < 0x100; i++)
      data[SINGLES / 4u + i] = rnd_single();
   for (i = 0; i < 0x100; i++)
      data[QUANTS / 4u + i] = rnd32();
   data[ADDRS / 4u]      = MMIO_REVISION;
   data[ADDRS / 4u + 1u] = MMIO_VOLUME;
   data[ADDRS / 4u + 2u] = GATHER_PIPE;
   data[ADDRS / 4u + 3u] = FAULTS + 0x1000u;
   for (i = 0; i < 0x200; i++)
      data[GPRS / 4u + i] = rnd(4) ? rnd32() : edges[rnd(6)];
   for (i = 0; i < 0x80; i++)
      put_double(FPRS + i * 8u, rnd_single());
   for (i = 0; i < 64; i++)
      put_ties(&data[TIES / 4u + i * 6u]);
   if (!faults)
      return;
   fill_page_table();
   for (i = 0; i < FRAMES * PAGE_SIZE / 4u; i++)
   {
      if (i < 16u * PAGE_SIZE / 4u)
         frames[i] = rnd32();
      else if (i < 24u * PAGE_SIZE / 4u)
         frames[i] = rnd_single();
      else if (i >= CODE_FRAMES * PAGE_SIZE / 4u)
         frames[i] = page_word(i % (PAGE_SIZE / 4u));
      else if (i & 1u)
         continue;
      else
         to_double(rnd_single(), &frames[i]);
   }
}

static void put32(FILE *f, u32 v)
{
   unsigned char b[4];
   b[0] = (unsigned char)(v >> 24);
   b[1] = (unsigned char)(v >> 16);
   b[2] = (unsigned char)(v >> 8);
   b[3] = (unsigned char)v;
   fwrite(b, 1, 4, f);
}

/* Writes what an exception interrupts, with the MMU off, and goes on: past a trap or a fault, or at
 * the instruction that floating point was off for or that a page was missing for. r1 holds the
 * vector. */
static void handler(void)
{
   static const u32 sprs[] = {26, 27, 0, XER, CTR, LR, 19, 18};
   u32 to_next[2];
   u32 to_end[3];
   u32 to_float, i;
   emit(d_form(36, 2, 0, SAVED_R2));
   emit((31u << 26) | (2u << 21) | (19u << 1)); /* mfcr */
   emit(d_form(36, 2, 0, SAVED_CR));
   emit(d_form(32, 2, 0, TRACE_NEXT));
   emit(d_form(36, 0, 2, 0));
   for (i = 3; i < 32; i++)
      emit(d_form(36, i, 2, i * 4u));
   emit(d_form(32, 3, 0, SAVED_R1));
   emit(d_form(36, 3, 2, 4));
   emit(d_form(32, 3, 0, SAVED_R2));
   emit(d_form(36, 3, 2, 8));
   emit(d_form(36, 1, 2, TRACE_SPRS));
   for (i = 0; i < 8; i++)
   {
      if (i == 2)
         read_cr(3, 4);
      else
         mfspr(3, sprs[i]);
      emit(d_form(36, 3, 2, TRACE_SPRS + 4u + i * 4u));
   }
   emit((31u << 26) | (3u << 21) | (83u << 1));
   emit(d_form(24, 3, 3, 0x2000));
   emit((31u << 26) | (3u << 21) | (146u << 1));
   for (i = 0; i < 32; i++)
      emit(d_form(54, i, 2, TRACE_FPRS + i * 8u));
   emit(d_form(14, 3, 2, TRACE_ENTRY));
   emit(d_form(36, 3, 0, TRACE_NEXT));
   emit(d_form(11, 0, 1, 0x800)); /* cmpwi */
   to_float = ncode;
   emit(0);

   /* a page that can be mapped is, and the instruction runs again: that of DAR, or of SRR0 where
    * there is no code */
   emit(d_form(11, 0, 1, 0x700));
   to_next[0] = ncode;
   emit(0);
   emit(d_form(11, 0, 1, 0x400));
   mfspr(3, 19);
   emit((16u << 26) | (4u << 21) | (2u << 16) | 8u); /* bne */
   mfspr(3, 26);
   emit(d_form(14, 6, 3, 0));
   emit((21u << 26) | (3u << 21) | (4u << 16) | (4u << 11) | (28u << 6) | (31u << 1));
   emit(d_form(11, 0, 4, PAGED >> 28));
   to_next[1] = ncode;
   emit(0);
   emit((21u << 26) | (3u << 21) | (3u << 16) | (24u << 11) | (21u << 6) | (27u << 1));
   li32(4, (DATA_ADDRESS & 0x01ffffffu) + PTES);
   emit(x_form(31, 3, 3, 4, 266, 0));
   emit(d_form(32, 4, 3, 0));
   emit(d_form(32, 5, 3, 8));
   emit(d_form(36, 5, 4, 4));
   emit(x_form(31, 0, 0, 0, 854, 0)); /* eieio */
   emit(d_form(32, 5, 3, 4));
   emit(d_form(36, 5, 4, 0));
   emit(x_form(31, 0, 0, 0, 598, 0));
   emit(d_form(32, 5, 3, 12));
   emit(d_form(11, 0, 5, 0));
   to_end[0] = ncode;
   emit(0);
   tlbie(6);
   to_end[1] = ncode;
   emit(0);

   code[to_next[0]] = (16u << 26) | (12u << 21) | (2u << 16) | ((ncode - to_next[0]) * 4u);
   code[to_next[1]] = (16u << 26) | (4u << 21) | (2u << 16) | ((ncode - to_next[1]) * 4u);
   mfspr(3, 26);
   emit(d_form(14, 3, 3, 4));
   mtspr(26, 3);
   to_end[2] = ncode;
   emit(0);

   code[to_float] = (16u << 26) | (12u << 21) | (2u << 16) | ((ncode - to_float) * 4u); /* beq */
   mfspr(3, 27);
   emit(d_form(24, 3, 3, 0x2000));
   mtspr(27, 3);

   code[to_end[0]] = (16u << 26) | (12u << 21) | (2u << 16) | ((ncode - to_end[0]) * 4u);
   for (i = 1; i < 3; i++)
      code[to_end[i]] = (18u << 26) | ((ncode - to_end[i]) * 4u);
   emit(d_form(32, 3, 0, SAVED_CR));
   emit((31u << 26) | (3u << 21) | (255u << 12) | (144u << 1));
   emit(d_form(32, 6, 2, 24));
   emit(d_form(32, 5, 2, 20));
   emit(d_form(32, 4, 2, 16));
   emit(d_form(32, 3, 2, 12));
   emit(d_form(32, 1, 0, SAVED_R1));
   emit(d_form(32, 2, 0, SAVED_R2));
   emit(0x4c000064u); /* rfi */
}

/* r3 is a vector, from here on this instruction and the next */
static void vector_word(u32 at, u32 word)
{
   li32(4, word);
   emit(d_form(36, 4, 3, at * 4u));
}

/* The vectors that are not the system call's: those of the exceptions above, and the decrementer's,
 * which leaves everything as it is */
static void vectors(u32 to)
{
   static const u32 exceptions[] = {0x300, 0x400, 0x700, 0x800};
   u32 i;
   for (i = 0; i < 4; i++)
   {
      li32(3, 0x80000000u + exceptions[i]);
      vector_word(0, d_form(36, 1, 0, SAVED_R1));
      vector_word(1, d_form(14, 1, 0, exceptions[i]));
      vector_word(2, (18u << 26) | (address_of(to) & 0x01fffffcu) | 2u); /* ba */
      emit(x_form(31, 0, 0, 3, 54, 0)); /* dcbst */
      emit(x_form(31, 0, 0, 3, 982, 0));
   }
   li32(3, 0x80000900u);
   vector_word(0, d_form(36, 1, 0, SAVED_DEC_R1));
   vector_word(1, d_form(14, 1, 0, TICKS));
   vector_word(2, (31u << 26) | (1u << 21) | spr_field(DEC) | (467u << 1));
   vector_word(3, d_form(32, 1, 0, SAVED_DEC_R1));
   vector_word(4, 0x4c000064u);
   emit(x_form(31, 0, 0, 3, 54, 0));
   emit(x_form(31, 0, 0, 3, 982, 0));
   li32(3, 0x80000000u + TRACE_NEXT);
   vector_word(0, TRACE_ADDRESS & 0x01ffffffu);
   li32(3, 0x123456u);
   emit(x_form(31, 3, FAULTS >> 28, 0, 210, 0)); /* mtsr */
   if (faults)
   {
      li32(3, VSID);
      emit(x_form(31, 3, PAGED >> 28, 0, 210, 0));
      li32(3, TABLE_ADDRESS & 0x01ffffffu); /* of 64 KiB, which start as zeros */
      mtspr(SDR1, 3);
   }
   li32(3, TICKS);
   mtspr(DEC, 3);
}

static void system_call_vector(void)
{
   u32 handler[9];
   const u32 at = ncode;
   u32 i;

   mtspr(274, 4);                               /* SPRG2 */
   emit((31u << 26) | (4u << 21) | (83u << 1)); /* mfmsr */
   emit(d_form(36, 4, 0, SYSCALL_MSR));
   mfspr(4, 26);
   emit(d_form(36, 4, 0, SYSCALL_MSR + 4u));
   mfspr(4, 27);
   emit(d_form(36, 4, 0, SYSCALL_MSR + 8u));
   mfspr(4, 274);
   emit(0x4c000064u);                           /* rfi */
   memcpy(handler, &code[at], sizeof(handler));
   ncode = at;

   li32(3, 0x80000c00u);
   for (i = 0; i < 9; i++)
   {
      li32(4, handler[i]);
      emit(d_form(36, 4, 3, i * 4u));
   }
   emit(x_form(31, 0, 0, 3, 54, 0));            /* dcbst */
   emit(x_form(31, 0, 0, 3, 982, 0));           /* icbi */
   li32(4, 32);
   emit(x_form(31, 0, 4, 3, 54, 0));
   emit(x_form(31, 0, 4, 3, 982, 0));
}

static int write_program(const char *path)
{
   /* GQR1-4: u8, u16, s8 and s16, each with a scale */
   static const u32 gqrs[] = {0x04040404u, 0x3c053c05u, 0x02060206u, 0x08070807u};
   u32 header[64];
   u32 i, over, handler_at;
   FILE *f;

   fill_data();
   routines();
   over = ncode;
   emit(0);
   handler_at = ncode;
   handler();
   code[over] = (18u << 26) | ((ncode - over) * 4u);

   vectors(handler_at);

   /* floating point and interrupts on, paired singles and quantized accesses on */
   emit((31u << 26) | (3u << 21) | (83u << 1));  /* mfmsr */
   emit(d_form(24, 3, 3, 0xa000));
   emit((31u << 26) | (3u << 21) | (146u << 1)); /* mtmsr */
   li32(3, 0xa0000000u);
   mtspr(HID2, 3);
   li32(3, 0);
   mtspr(GQR0, 3);
   mtspr(XER, 3);
   mtspr(CTR, 3);
   mtspr(LR, 3);
   for (i = 0; i < 4; i++)
   {
      li32(3, gqrs[i]);
      mtspr(GQR0 + 1u + i, 3);
   }

   /* the system call's handler keeps what the exception set and returns to the next instruction */
   system_call_vector();
   emit((19u << 26) | (150u << 1));              /* isync */

   /* where the gather pipe writes: 64 KiB of its own */
   li32(3, 0xcc003000u);
   li32(4, 0x00780000u);
   emit(d_form(36, 4, 3, 0x0c));
   emit(d_form(36, 4, 3, 0x14));
   li32(4, 0x0078ffe0u);
   emit(d_form(36, 4, 3, 0x10));

   li32(31, DATA_ADDRESS);
   li32(30, LOG_ADDRESS);
   for (i = 0; i < CASES; i++)
      one_case();
   li32(4, MARKER);
   emit(d_form(36, 4, 30, 0));
   if (cached)
   {
      /* All of the cache's sets and ways, by loads of twice as many lines as it has. No interrupt
       * is to use one again before. */
      emit((31u << 26) | (3u << 21) | (83u << 1)); /* mfmsr */
      emit((21u << 26) | (3u << 21) | (3u << 16) | (17u << 6) | (15u << 1)); /* without EE */
      emit((31u << 26) | (3u << 21) | (146u << 1)); /* mtmsr */
      li32(3, 0x80200000u);
      li32(4, 0x800u);
      mtspr(CTR, 4);
      emit(d_form(32, 4, 3, 0));
      emit(d_form(14, 3, 3, 32));
      emit(0x4200fff8u); /* bdnz */
   }
   emit(18u << 26); /* b . */

   /* whole 32-byte blocks */
   while (ncode & 7u)
      emit(0x60000000u);
   f = fopen(path, "wb");
   if (!f)
   {
      perror(path);
      return 1;
   }
   memset(header, 0, sizeof(header));
   header[0]      = 0x100;
   header[7]      = 0x100 + ncode * 4u;
   header[18]     = LOAD_ADDRESS;
   header[18 + 7] = DATA_ADDRESS;
   header[36]     = ncode * 4u;
   header[36 + 7] = DATA_SIZE;
   header[56]     = LOAD_ADDRESS;
   if (faults)
   {
      header[8]      = header[7] + DATA_SIZE;
      header[18 + 8] = FRAMES_ADDRESS;
      header[36 + 8] = sizeof(frames);
   }
   for (i = 0; i < 64; i++)
      put32(f, header[i]);
   for (i = 0; i < ncode; i++)
      put32(f, code[i]);
   for (i = 0; i < DATA_SIZE / 4u; i++)
      put32(f, data[i]);
   for (i = 0; faults && i < FRAMES * PAGE_SIZE / 4u; i++)
      put32(f, frames[i]);
   fclose(f);
   printf("%u instructions, %u cases\n", (unsigned)ncode, (unsigned)CASES);
   return 0;
}

#define COMPARED ((LOG_ADDRESS - DATA_ADDRESS) + CASES * LOG_SIZE + 4u)
#define LOADED ((TRACE_ADDRESS - DATA_ADDRESS) + TRACES * TRACE_ENTRY)

static unsigned char *load(const char *path)
{
   unsigned char *p = (unsigned char*)malloc(LOADED);
   FILE *f          = fopen(path, "rb");
   if (!f || !p || fseek(f, (long)(DATA_ADDRESS & 0x01ffffffu), SEEK_SET) ||
       fread(p, 1, LOADED, f) != LOADED)
   {
      fprintf(stderr, "regfuzz: cannot read %s\n", path);
      exit(2);
   }
   fclose(f);
   return p;
}

static u32 word_at(const unsigned char *p)
{
   return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

/* The first exception that differs, and by what registers. Returns whether one does; count gets how
 * many there were. */
static int compare_traces(const unsigned char *a, const unsigned char *b, u32 *count)
{
   static const char *const special[] = {"vector", "SRR0", "SRR1", "CR", "XER", "CTR", "LR", "DAR",
                                         "DSISR"};
   u32 n, at;
   for (n = 0; n < TRACES && word_at(a + n * TRACE_ENTRY + TRACE_SPRS); n++)
   {
      const unsigned char *x = a + n * TRACE_ENTRY;
      const unsigned char *y = b + n * TRACE_ENTRY;
      if (!memcmp(x, y, TRACE_ENTRY))
         continue;
      printf("exception %u, %03x at %08x\n", (unsigned)n, (unsigned)word_at(x + TRACE_SPRS),
             (unsigned)word_at(x + TRACE_SPRS + 4));
      for (at = 0; at < TRACE_ENTRY; at += 4)
      {
         if (word_at(x + at) == word_at(y + at))
            continue;
         if (at < TRACE_SPRS)
            printf("   r%u", (unsigned)(at / 4u));
         else if (at < TRACE_SPRS + sizeof(special) / sizeof(special[0]) * 4u)
            printf("   %s", special[(at - TRACE_SPRS) / 4u]);
         else
            printf("   f%u %s", (unsigned)((at - TRACE_FPRS) / 8u), (at & 4u) ? "low" : "high");
         printf(": %08x %08x\n", (unsigned)word_at(x + at), (unsigned)word_at(y + at));
      }
      return 1;
   }
   *count = n;
   return n < TRACES && word_at(b + n * TRACE_ENTRY + TRACE_SPRS);
}

static int compare(const char *path_a, const char *path_b)
{
   static const char *const special[] = {"CR", "XER", "CTR", "LR"};
   const u32 log            = LOG_ADDRESS - DATA_ADDRESS;
   unsigned char *a         = load(path_a);
   unsigned char *b         = load(path_b);
   const unsigned char *end = a + COMPARED - 4u;
   u32 i, n, shown          = 0;
   u32 traces               = 0;

   if (end[0] != 0x60 || end[1] != 0x0d || end[2] != 0xf0 || end[3] != 0x0d)
   {
      printf("the program did not finish\n");
      shown = 8;
   }
   if (compare_traces(a + (TRACE_ADDRESS - DATA_ADDRESS), b + (TRACE_ADDRESS - DATA_ADDRESS),
                      &traces))
      shown = 8;
   else if (!traces || traces == TRACES)
   {
      printf("%u exceptions\n", (unsigned)traces);
      shown = 8;
   }
   /* the log first, whose order is the program's, then the data */
   for (n = 0; n < COMPARED && shown < 8; n += 4)
   {
      i = (n + log) % COMPARED;
      /* what follows the first case that differs follows from it */
      if (shown && (i < log || (i - log) % LOG_SIZE == 0))
         break;
      if (!memcmp(a + i, b + i, 4))
         continue;
      shown++;
      if (i < log)
         printf("data +0x%04x", (unsigned)i);
      else
      {
         const u32 at = (i - log) % LOG_SIZE;
         printf("case %u ", (unsigned)((i - log) / LOG_SIZE));
         if (at < 0x78)
            printf("r%u", (unsigned)(at / 4u));
         else if (at < 0x88)
            printf("%s", special[(at - 0x78) / 4u]);
         else
            printf("f%u ps%u%s", (unsigned)((at - LOG_FPRS) / 8u % 32u),
                   (unsigned)((at - LOG_FPRS) / 0x100u), (at & 4u) ? " low" : " high");
      }
      printf(": %02x%02x%02x%02x %02x%02x%02x%02x\n", a[i], a[i + 1], a[i + 2], a[i + 3], b[i],
             b[i + 1], b[i + 2], b[i + 3]);
   }
   free(a);
   free(b);
   return shown != 0;
}

int main(int argc, char **argv)
{
   int i;
   if (argc == 4 && !strcmp(argv[1], "-c"))
      return compare(argv[2], argv[3]);
   if (argc < 2)
   {
      fprintf(stderr, "usage: regfuzz <out.dol> [seed] [faults] [cached] | "
            "regfuzz -c <ram a> <ram b>\n");
      return 2;
   }
   for (i = 3; i < argc; i++)
   {
      faults |= !strcmp(argv[i], "faults");
      cached |= !strcmp(argv[i], "cached");
   }
   state = (argc > 2 ? (u32)strtoul(argv[2], NULL, 0) : 1u) * 0x9e3779b9u + 1u;
   if (!state)
      state = 1;
   return write_program(argv[1]);
}
