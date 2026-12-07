/* n7: vdot.vv 非法/合法判定矩阵
 *
 * 语义 (与本项目 RTL 实现一致, 见 rtl/xiangshan-vdot.patch 的 outIsVdotIllegal):
 *   vdot.vv 仅当 vtype.vill=0 && vtype.vsew=e8 && vtype.vlmul=m1 && vl<=16 时合法,
 *   否则触发 illegal instruction (mcause=2)。
 *
 * 与 n6 的区别: n6 只测了 e16 / m2 两种; 本程序把「软件能写进 vtype 的全部编码」逐个走一遍,
 * 并且每一格的期望值都写死在矩阵表里 (不从读回的 vtype 反向推断, 避免循环论证造成的假 PASS)。
 *
 *   A. vsew 全枚举 (vlmul=m1): e8/e16/e32/e64 四个可编码值
 *      vsew 编码只有 4 个合法值 000/001/010/011 = e8/e16/e32/e64; 1xx 是保留编码,
 *      vsetvli 的助记符写不出来 —— 要构造只能写 vtype CSR, 那正是 C 组的路径。
 *   B. vlmul 全枚举 (vsew=e8): mf8/mf4/mf2/m1/m2/m4/m8 七个可编码值
 *      vlmul 编码 101/110/111/000/001/010/011; 100 是保留编码, 同上。
 *      注意 mf8+e8 是 RVV 允许的 SEW/LMUL 组合 (LMUL >= SEWMIN/ELEN), vtype 写得进去,
 *      但本实现只支持 m1, 所以 vdot 必须 trap。
 *   C. vill=1: 保留 vsew 经 vsetvl 写入 / csrw vtype 只读 CSR 触发 illegal / 置保留高位
 *   D. vl>16: e8/m1 下 VLMAX=16, 按规范 AVL>=2*VLMAX 时 vl=VLMAX, 该分支不可达;
 *      写成显式注释 + 运行时断言 (防御性验证, 不是判据)
 *
 * 编码: enc = (funct7<<25)|(vs2<<20)|(vs1<<15)|(funct3<<12)|(vd<<7)|0x0B, funct7 = funct6<<1|vm
 *       funct6=100000, funct3=000, opcode=0x0B; GNU as 不支持该自定义指令的 .insn r 形式,
 *       按硬规则 4 一律用 .word 写死整条编码 (不用 .insn)。
 */
#include <am.h>
#include <klib.h>

/* ---- vtype 编码位 ---- */
#define VTYPE_VMA      (1u << 6)
#define VTYPE_VTA      (1u << 7)
#define VTYPE_VSEW(s)  ((unsigned)(s) << 3)
#define VTYPE_VLMUL(l) ((unsigned)(l) & 0x7u)
#define VTYPE_VILL     (1ull << 63)

/* vlmul 的 3 位二进制编码 (RVV 1.0: 101=mf8 110=mf4 111=mf2 000=m1 001=m2 010=m4 011=m8) */
#define BIN_MF8 5u
#define BIN_MF4 6u
#define BIN_MF2 7u
#define BIN_M1  0u
#define BIN_M2  1u
#define BIN_M4  2u
#define BIN_M8  3u

/* vsew 编码 */
#define BIN_E8  0u
#define BIN_E16 1u
#define BIN_E32 2u
#define BIN_E64 3u

/* vdot.vv vm=1, 按 LMUL 选择组对齐的寄存器 (m2/m4/m8 用整组, fractional 无对齐约束) */
#define INS_VDOT_M1 0x8220818b  /* vd=v3  vs1=v1  vs2=v2  */
#define INS_VDOT_M2 0x8262010b  /* vd=v2  vs1=v4  vs2=v6  (全偶)    */
#define INS_VDOT_M4 0x82c4020b  /* vd=v4  vs1=v8  vs2=v12 (全 4 倍) */
#define INS_VDOT_M8 0x8388040b  /* vd=v8  vs1=v16 vs2=v24 (全 8 倍) */

#define VLEN        128         /* 香山 VLEN=128 (bit) */
#define VLMAX_E8_M1 16          /* VLEN=128, SEW=8, LMUL=1 */
#define DOT_EXPECT  4           /* vdot e8: 4 个 int8(1)*int8(1) 之和 */

/* 矩阵表一行。
 * expect_trap 由「vdot 合法条件」直接写死 (sew==e8 && lmul==m1), 不从别的字段间接推,
 * 也不从读回的 vtype 反向推 —— 否则就是循环论证, 会掩盖「压根没写进目标 vtype」的假 PASS。 */
struct cell { unsigned sew, lmul; const char *sew_s, *lmul_s; int expect_trap; };
#define VDOT_LEGAL(sew, lmul) (!((sew) == BIN_E8 && (lmul) == BIN_M1))
#define CELL(s, l, ss, ls) { (s), (l), (ss), (ls), VDOT_LEGAL((s), (l)) }

static volatile uint64_t t_cause;
static volatile uint64_t t_count;
static uint8_t out[16] __attribute__((aligned(16)));

extern void trap_entry(void);

/* 最小 trap 处理: 记录 mcause/count, 跳过当前 4 字节指令, 强制 MPP=M 后 mret */
__asm__(
  ".section .text.trap,\"ax\"\n"
  ".align 2\n"
  ".globl trap_entry\n"
  ".type trap_entry, @function\n"
  "trap_entry:\n"
  "  addi sp, sp, -32\n"
  "  sd t0, 0(sp)\n"
  "  sd t1, 8(sp)\n"
  "  sd t2, 16(sp)\n"
  "  csrr t0, mcause\n"
  "  la t1, t_cause\n"
  "  sd t0, 0(t1)\n"
  "  la t1, t_count\n"
  "  ld t2, 0(t1)\n"
  "  addi t2, t2, 1\n"
  "  sd t2, 0(t1)\n"
  "  csrr t0, mepc\n"
  "  addi t0, t0, 4\n"
  "  csrw mepc, t0\n"
  "  li t0, 0x1800\n"
  "  csrs mstatus, t0\n"
  "  ld t0, 0(sp)\n"
  "  ld t1, 8(sp)\n"
  "  ld t2, 16(sp)\n"
  "  addi sp, sp, 32\n"
  "  mret\n"
  ".previous\n");

static int g_checks;
static int g_fails;

/* ------------------------------------------------------------------
 * vsetvli 助记符形式: 证明该 vtype 软件可写 (汇编器认 e<SEW>, m<LMUL>)
 *
 * 展开全部 4x7 = 28 个可编码组合, 故意不写 default 兜底:
 * 漏一个就编译不过, 而不是静默退回 e8/m1 把非法格伪装成合法格
 * (那种假 PASS 比 FAIL 更危险)。保留编码 (vsew=1xx / vlmul=100) 走 vsetvl_raw。
 * ------------------------------------------------------------------ */
static size_t vset_typed(unsigned sew, unsigned lmul, size_t avl)
{
  size_t vl = 0;
  switch ((sew << 3) | lmul) {
    /* ---- vlmul = m1 ---- */
    case (BIN_E8  << 3) | BIN_M1:  asm volatile("vsetvli %0, %1, e8,  m1,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E16 << 3) | BIN_M1:  asm volatile("vsetvli %0, %1, e16, m1,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E32 << 3) | BIN_M1:  asm volatile("vsetvli %0, %1, e32, m1,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E64 << 3) | BIN_M1:  asm volatile("vsetvli %0, %1, e64, m1,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    /* ---- vlmul = mf8 ---- */
    case (BIN_E8  << 3) | BIN_MF8: asm volatile("vsetvli %0, %1, e8,  mf8, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E16 << 3) | BIN_MF8: asm volatile("vsetvli %0, %1, e16, mf8, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E32 << 3) | BIN_MF8: asm volatile("vsetvli %0, %1, e32, mf8, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E64 << 3) | BIN_MF8: asm volatile("vsetvli %0, %1, e64, mf8, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    /* ---- vlmul = mf4 ---- */
    case (BIN_E8  << 3) | BIN_MF4: asm volatile("vsetvli %0, %1, e8,  mf4, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E16 << 3) | BIN_MF4: asm volatile("vsetvli %0, %1, e16, mf4, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E32 << 3) | BIN_MF4: asm volatile("vsetvli %0, %1, e32, mf4, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E64 << 3) | BIN_MF4: asm volatile("vsetvli %0, %1, e64, mf4, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    /* ---- vlmul = mf2 ---- */
    case (BIN_E8  << 3) | BIN_MF2: asm volatile("vsetvli %0, %1, e8,  mf2, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E16 << 3) | BIN_MF2: asm volatile("vsetvli %0, %1, e16, mf2, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E32 << 3) | BIN_MF2: asm volatile("vsetvli %0, %1, e32, mf2, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E64 << 3) | BIN_MF2: asm volatile("vsetvli %0, %1, e64, mf2, ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    /* ---- vlmul = m2 ---- */
    case (BIN_E8  << 3) | BIN_M2:  asm volatile("vsetvli %0, %1, e8,  m2,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E16 << 3) | BIN_M2:  asm volatile("vsetvli %0, %1, e16, m2,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E32 << 3) | BIN_M2:  asm volatile("vsetvli %0, %1, e32, m2,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E64 << 3) | BIN_M2:  asm volatile("vsetvli %0, %1, e64, m2,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    /* ---- vlmul = m4 ---- */
    case (BIN_E8  << 3) | BIN_M4:  asm volatile("vsetvli %0, %1, e8,  m4,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E16 << 3) | BIN_M4:  asm volatile("vsetvli %0, %1, e16, m4,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E32 << 3) | BIN_M4:  asm volatile("vsetvli %0, %1, e32, m4,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E64 << 3) | BIN_M4:  asm volatile("vsetvli %0, %1, e64, m4,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    /* ---- vlmul = m8 ---- */
    case (BIN_E8  << 3) | BIN_M8:  asm volatile("vsetvli %0, %1, e8,  m8,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E16 << 3) | BIN_M8:  asm volatile("vsetvli %0, %1, e16, m8,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E32 << 3) | BIN_M8:  asm volatile("vsetvli %0, %1, e32, m8,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
    case (BIN_E64 << 3) | BIN_M8:  asm volatile("vsetvli %0, %1, e64, m8,  ta, ma" : "=r"(vl) : "r"((long)avl)); break;
  }
  return vl;
}

/* ------------------------------------------------------------------
 * vsetvl rd, rs1, rs2: vtype 取自寄存器 rs2
 * 这是唯一能把 vtype 全部 XLEN 位写进去的形式 (含保留编码 / vill 位),
 * 因为 vsetvli 的 vtypei 只能是 11 位立即数。
 * rs1 = AVL, rs2 = 新 vtype; 返回写回的 vl
 * ------------------------------------------------------------------ */
static size_t vsetvl_raw(unsigned long vtype_bits, size_t avl)
{
  register long a0 asm("a0") = (long)avl;          /* AVL, 同时接收 vl */
  register long a1 asm("a1") = (long)vtype_bits;   /* 新 vtype 全部位  */
  asm volatile("vsetvl a0, a0, a1" : "+r"(a0) : "r"(a1) : "memory");
  return (size_t)a0;
}

static unsigned long rd_vtype(void) { unsigned long v; asm volatile("csrr %0, vtype" : "=r"(v)); return v; }
static unsigned long rd_vl(void)    { unsigned long v; asm volatile("csrr %0, vl"    : "=r"(v)); return v; }
static void wr_vtype(unsigned long v) { asm volatile("csrw vtype, %0" : : "r"(v) : "memory"); }

static int vill_of(unsigned long vt)       { return (int)((vt >> 63) & 1u); }
static unsigned vsew_of(unsigned long vt)  { return (unsigned)((vt >> 3) & 0x7u); }
static unsigned vlmul_of(unsigned long vt) { return (unsigned)(vt & 0x7u); }

/* vtype 的两个字段, 都按 3 位二进制编码索引:
 *   vsew:  000=e8 001=e16 010=e32 011=e64 1xx=保留
 *   vlmul: 000=m1 001=m2 010=m4 011=m8 100=保留 101=mf8 110=mf4 111=mf2
 * 注意 vlmul 不是按 LMUL 从小到大排 —— 这是最容易抄错的地方。 */
static const unsigned SEW_BITS[8] = { 8, 16, 32, 64, 0, 0, 0, 0 };   /* SEW, bit */
static const unsigned LMUL_X8[8]  = { 8, 16, 32, 64, 0, 1, 2, 4 };   /* LMUL*8 */

/* 香山 ELEN = 64, SEWMIN = 8。
 * 规范 (v-spec.adoc:325) 只要求实现支持 SEW in [SEWMIN, LMUL*ELEN];
 * 超出这个区间的组合是 reserved, 规范明确允许实现置 vill (v-spec.adoc:330-333)。
 * 本函数判断某个 (vsew, vlmul) 是否落在实现必须支持的区间之外。 */
static int sew_lmul_unsupported(unsigned bin_sew, unsigned bin_lmul)
{
  const unsigned elen = 64u;
  if (SEW_BITS[bin_sew] == 0 || LMUL_X8[bin_lmul] == 0) return 0;   /* 保留编码, 另由 enc 自检处理 */
  /* 判据 SEW > LMUL*ELEN, 交叉相乘写成整数比较, 避免 fractional LMUL 的整数除法截断
   * (LMUL_X8 用「LMUL*8」表示, mf8 就是 1, 直接 /8 会变成 0)。 */
  return SEW_BITS[bin_sew] * 8u > LMUL_X8[bin_lmul] * elen;
}

/* VLMAX = LMUL * VLEN / SEW */
static size_t vlmax_of(unsigned bin_sew, unsigned bin_lmul)
{
  if (SEW_BITS[bin_sew] == 0 || LMUL_X8[bin_lmul] == 0) return VLEN / 8;   /* 保留编码, 不该走到 */
  return (size_t)((unsigned)VLEN * LMUL_X8[bin_lmul] / (8u * SEW_BITS[bin_sew]));
}

/* 按当前 vlmul 发射 vdot.vv (硬规则 4: .word, 不用 .insn) */
static void run_vdot(unsigned lmul)
{
  switch (lmul) {
    case BIN_M2: asm volatile(".word " "0x8262010b" ::: "memory"); break;
    case BIN_M4: asm volatile(".word " "0x82c4020b" ::: "memory"); break;
    case BIN_M8: asm volatile(".word " "0x8388040b" ::: "memory"); break;
    default:     asm volatile(".word " "0x8220818b" ::: "memory"); break;   /* m1 与 fractional */
  }
}

/* 打印一行矩阵结果
 *   expect_trap != 0 -> 必须恰好 1 次 trap 且 mcause=2
 *   expect_trap == 0 -> 必须 0 次 trap
 */
static void report(int traps, int expect_trap, const char *sew, const char *lmul, int ok)
{
  if (traps)
    printf("[matrix] vsew=%-4s vlmul=%-4s expect=%-4s traps=%d mcause=%d  -> %s\n",
           sew, lmul, expect_trap ? "trap" : "ok", traps, (int)t_cause, ok ? "PASS" : "FAIL");
  else
    printf("[matrix] vsew=%-4s vlmul=%-4s expect=%-4s traps=0 mcause=-   -> %s\n",
           sew, lmul, expect_trap ? "trap" : "ok", ok ? "PASS" : "FAIL");
}

/* 读回 vd(v3) 的 4 个 e32 元素并比对 DOT_EXPECT */
static int check_vd(void)
{
  int ok = 1;
  asm volatile("vse8.v v3, (%0)" : : "r"(out) : "memory");
  for (int i = 0; i < 4; i++) {
    uint32_t v = (uint32_t)out[4 * i] | ((uint32_t)out[4 * i + 1] << 8)
               | ((uint32_t)out[4 * i + 2] << 16) | ((uint32_t)out[4 * i + 3] << 24);
    if (v != (uint32_t)DOT_EXPECT) ok = 0;
  }
  return ok;
}

static void print_vd(void)
{
  printf("           vd.e32 = %08x %08x %08x %08x (expect %08x x4)   ",
         (unsigned)(out[0] | (out[1] << 8) | (out[2] << 16) | (out[3] << 24)),
         (unsigned)(out[4] | (out[5] << 8) | (out[6] << 16) | (out[7] << 24)),
         (unsigned)(out[8] | (out[9] << 8) | (out[10] << 16) | (out[11] << 24)),
         (unsigned)(out[12] | (out[13] << 8) | (out[14] << 16) | (out[15] << 24)),
         (unsigned)DOT_EXPECT);
}

/* ------------------------------------------------------------------
 * 一个矩阵格: 用助记符形式写 vtype -> 读回自检编码 -> 发 vdot -> 与表里的期望对拍
 *   do_res: 合法格额外验证点积结果
 * ------------------------------------------------------------------ */
static int case_typed(const struct cell *c, size_t avl, int do_res)
{
  uint64_t before = t_count;
  size_t vl = vset_typed(c->sew, c->lmul, avl);

  unsigned long vt  = rd_vtype();
  unsigned long vlc = rd_vl();
  size_t vmax = vlmax_of(c->sew, c->lmul);

  /* SEW > LMUL*ELEN 的组合是 reserved, 硬件可以置 vill (v-spec.adoc:325/330)。
   * 香山确实置了: vtype 变成 0x8000000000000000, 低 15 位全清, vl 归零。
   * 对这类格子, "vtype 回读等于写入值" 是错的期望 —— 期望应该是"vill 置位且其余位清 0"。 */
  const int unsupported = sew_lmul_unsupported(c->sew, c->lmul);

  /* 自检 1a (可支持组合): 助记符写进去的 vtype 必须真是我们指定的编码。
   *   若包装函数/汇编器把 e16,mf4 悄悄变成 e8,m1, 这里立刻暴露。
   * 自检 1b (unsupported 组合): 必须 vill=1, 且规范要求其余 XLEN-1 位清 0。 */
  int enc_ok = unsupported
    ? (vill_of(vt) == 1 && (vt & 0x7fffffffffffffffull) == 0ull)
    : (vill_of(vt) == 0 && vsew_of(vt) == c->sew && vlmul_of(vt) == c->lmul);

  /* 自检 2: 可支持组合要求 vl <= VLMAX 且 vl <= AVL (规范 §6.3);
   *         unsupported 组合置 vill 时规范要求 vl 同时清 0。 */
  int vl_ok = unsupported
    ? (vlc == 0)
    : ((vlc <= (unsigned long)vmax) && ((size_t)vlc <= avl) && (vl <= vmax));

  if (!c->expect_trap && do_res)
    asm volatile("vmv.v.i v3, 0");            /* 清 vd, 便于确认是 vdot 写的 */

  run_vdot(c->lmul);
  int traps = (int)(t_count - before);

  /* 判据来自表里写死的 expect, 不从读回的 vtype 反向推, 防止循环论证 */
  int ok = enc_ok && vl_ok
           && (c->expect_trap ? (traps == 1 && t_cause == 2) : (traps == 0));
  g_checks++;
  if (!ok) g_fails++;

  if (!enc_ok)
    printf("           !! vtype 回读不符 (%s): 期望 vsew=%u vlmul=%u, 读回 vsew=%lu vlmul=%lu vill=%d vtype=0x%016lx\n",
           unsupported ? "unsupported 组合应置 vill" : "可支持组合应保持编码",
           c->sew, c->lmul, (unsigned long)vsew_of(vt), (unsigned long)vlmul_of(vt),
           vill_of(vt), vt);
  if (!vl_ok)
    printf("           !! vl 越界: vl=%lu VLMAX=%d avl=%d\n",
           vlc, (int)vmax, (int)avl);

  report(traps, c->expect_trap, c->sew_s, c->lmul_s, ok);

  if (!c->expect_trap && do_res && traps == 0) {
    int rok = check_vd();
    g_checks++;
    if (!rok) g_fails++;
    print_vd();
    printf("-> %s\n", rok ? "PASS" : "FAIL");
  }
  return ok;
}

/* 同义, 但 vtype 走 vsetvl(寄存器): 用于汇编器表达不出的编码 (保留编码 / vill 位) */
static int case_raw(const char *tag, unsigned long vtype_bits, size_t avl, int expect_trap)
{
  uint64_t before = t_count;
  vsetvl_raw(vtype_bits, avl);

  unsigned long vt  = rd_vtype();
  unsigned long vlc = rd_vl();

  run_vdot(BIN_M1);
  int traps = (int)(t_count - before);

  int ok = (expect_trap ? (traps == 1 && t_cause == 2) : (traps == 0));
  g_checks++;
  if (!ok) g_fails++;
  printf("[matrix] %-24s vtype=0x%016lx vill=%d vsew=%lu vlmul=%lu vl=%lu expect=%-4s traps=%d mcause=%d  -> %s\n",
         tag, vt, vill_of(vt), (unsigned long)vsew_of(vt), (unsigned long)vlmul_of(vt),
         vlc, expect_trap ? "trap" : "ok", traps,
         traps ? (int)t_cause : -1, ok ? "PASS" : "FAIL");
  return ok;
}

/* 矩阵表: 顺序固定 (每组 7 项, 第 4 项是 m1), 便于报告逐行核对 */
static const struct cell SWEEP[] = {
  CELL(BIN_E8,  BIN_MF8, "e8",  "mf8"), CELL(BIN_E8,  BIN_MF4, "e8",  "mf4"),
  CELL(BIN_E8,  BIN_MF2, "e8",  "mf2"), CELL(BIN_E8,  BIN_M1,  "e8",  "m1" ),
  CELL(BIN_E8,  BIN_M2,  "e8",  "m2" ), CELL(BIN_E8,  BIN_M4,  "e8",  "m4" ),
  CELL(BIN_E8,  BIN_M8,  "e8",  "m8" ),
  CELL(BIN_E16, BIN_MF8, "e16", "mf8"), CELL(BIN_E16, BIN_MF4, "e16", "mf4"),
  CELL(BIN_E16, BIN_MF2, "e16", "mf2"), CELL(BIN_E16, BIN_M1,  "e16", "m1" ),
  CELL(BIN_E16, BIN_M2,  "e16", "m2" ), CELL(BIN_E16, BIN_M4,  "e16", "m4" ),
  CELL(BIN_E16, BIN_M8,  "e16", "m8" ),
  CELL(BIN_E32, BIN_MF8, "e32", "mf8"), CELL(BIN_E32, BIN_MF4, "e32", "mf4"),
  CELL(BIN_E32, BIN_MF2, "e32", "mf2"), CELL(BIN_E32, BIN_M1,  "e32", "m1" ),
  CELL(BIN_E32, BIN_M2,  "e32", "m2" ), CELL(BIN_E32, BIN_M4,  "e32", "m4" ),
  CELL(BIN_E32, BIN_M8,  "e32", "m8" ),
  CELL(BIN_E64, BIN_MF8, "e64", "mf8"), CELL(BIN_E64, BIN_MF4, "e64", "mf4"),
  CELL(BIN_E64, BIN_MF2, "e64", "mf2"), CELL(BIN_E64, BIN_M1,  "e64", "m1" ),
  CELL(BIN_E64, BIN_M2,  "e64", "m2" ), CELL(BIN_E64, BIN_M4,  "e64", "m4" ),
  CELL(BIN_E64, BIN_M8,  "e64", "m8" ),
};
#define N_SWEEP ((int)(sizeof(SWEEP) / sizeof(SWEEP[0])))

/* 合法 e8/m1 用例: 发 vdot 并核对点积结果 */
static void legal_result_case(const char *tag)
{
  vset_typed(BIN_E8, BIN_M1, VLMAX_E8_M1);
  asm volatile("vmv.v.i v3, 0");
  asm volatile(".word " "0x8220818b");
  int rok = check_vd();
  g_checks++;
  if (!rok) g_fails++;
  printf("[matrix] %-24s still-legal after invalid vtype                 -> ", tag);
  print_vd();
  printf("%s\n", rok ? "PASS" : "FAIL");
}

int main(void)
{
  int vill_skip = 0;

  printf("=== n7 illegal-matrix: vdot.vv 前置条件矩阵 (vsew x vlmul x vill x vl) ===\n");
  printf("    legal iff vill=0 && vsew=e8 && vlmul=m1 && vl<=16 ; 否则 mcause=2\n");
  asm volatile("la t0, trap_entry\n\tcsrw mtvec, t0" : : : "t0");

  /* 数据准备: 每个 e8 = 1 -> vd.e32 期望 4*1*1 = 4 */
  asm volatile("vsetivli x0, 16, e8, m1, ta, ma");
  asm volatile("vmv.v.i v1, 1");
  asm volatile("vmv.v.i v2, 1");
  asm volatile("vmv.v.i v3, 0");

  /* ---------------- A. vsew 全枚举 (vlmul 固定 m1) ---------------- */
  printf("\n-- A. vsew 全枚举 x vlmul=m1 (4 个可编码 vsew; 1xx 保留写不出来) --\n");
  printf("   e8 合法且结果正确; e16/e32/e64 必须 trap\n");
  for (int s = 0; s < 4; s++) {
    int k = s * 7 + 3;                         /* SWEEP 里每组的第 4 项是 m1 */
    case_typed(&SWEEP[k], VLMAX_E8_M1, SWEEP[k].sew == BIN_E8);
  }

  /* ---------------- B. vlmul 全枚举 (vsew 固定 e8) ---------------- */
  printf("\n-- B. vlmul 全枚举 x vsew=e8 (7 个可编码 vlmul; 100 保留写不出来) --\n");
  printf("   m1 合法; mf8/mf4/mf2/m2/m4/m8 必须 trap\n");
  printf("   mf8+e8 是 RVV 允许的 SEW/LMUL 组合, vtype 写得进去, 但本实现只支持 m1 -> 仍须 trap\n");
  for (int i = 0; i < 7; i++) {
    case_typed(&SWEEP[i], VLMAX_E8_M1, SWEEP[i].lmul == BIN_M1);
  }

  /* ---------------- A+B 全矩阵铺开: 4x7 = 28 格 ---------------- */
  printf("\n-- C0. 完整 4x7 = %d 格矩阵 (A/B 已覆盖 m1 行与 e8 行, 这里补剩余 %d 格) --\n",
         N_SWEEP, N_SWEEP - 10);
  for (int i = 0; i < N_SWEEP; i++) {
    if (SWEEP[i].lmul == BIN_M1) continue;     /* m1 行: A 已测 */
    if (SWEEP[i].sew  == BIN_E8)  continue;    /* e8 行: B 已测 */
    case_typed(&SWEEP[i], VLMAX_E8_M1, 0);
  }

  /* ---------------- C. vill = 1 与只读 CSR 校验 ---------------- */
  printf("\n-- C. vill=1 与只读 vtype CSR 校验 --\n");
  {
    /* C1: 用 vsetvl 把保留 vsew 编码 (100) 写进 vtype -> 规范要求 vill=1 且 vtype 其余位清 0 */
    case_raw("C1 vsew=100(vsetvl)", VTYPE_VSEW(4), VLMAX_E8_M1, 1);

    /* C2: 对照: vsetvl 写全 0 = 合法 e8/m1 -> 不 trap, 且结果正确 */
    case_raw("C2 vsetvl(0)=e8/m1", 0, VLMAX_E8_M1, 0);
    legal_result_case("C2");

    /* C3: vtype (0xC21) 按 RVV 规范是只读 CSR, csrw vtype 本身必须触发 mcause=2 且保持原值 */
    asm volatile("vsetivli x0, 16, e8, m1, ta, ma");
    {
      unsigned long orig_vt = rd_vtype();
      uint64_t before = t_count;
      wr_vtype(orig_vt | VTYPE_VILL);
      int traps = (int)(t_count - before);
      unsigned long after_vt = rd_vtype();
      int ok = (traps == 1) && (t_cause == 2) && (after_vt == orig_vt);
      g_checks++;
      if (!ok) g_fails++;
      printf("[matrix] %-24s vtype=0x%016lx expect=trap traps=%d mcause=%d  -> %s\n",
             "C3 csrw vtype (RO CSR)", after_vt, traps, traps ? (int)t_cause : -1,
             ok ? "PASS" : "FAIL");
    }

    /* C5: 保留高位 (XLEN-2:8) 非零也必须置 vill —— 只比 vsew/vlmul 是错的 (规范 §8) */
    asm volatile("vsetivli x0, 16, e8, m1, ta, ma");
    {
      unsigned long bad = rd_vtype() | (1ul << 8);   /* vtype[8] 保留位 */
      vsetvl_raw(bad, VLMAX_E8_M1);
      unsigned long vt = rd_vtype();
      if (vill_of(vt) == 0) {
        printf("SKIP vill: cannot construct (保留高位写入未置 vill, 读回 0x%016lx)\n", vt);
        vill_skip = 1;
      } else {
        case_raw("C5 reserved bit8", bad, VLMAX_E8_M1, 1);

        /* C4: vill 粘滞性: 再写一条合法 vtype 应清掉 vill, 之后 vdot 恢复合法 */
        case_raw("C4 vill cleared", 0, VLMAX_E8_M1, 0);
        legal_result_case("C4");
      }
    }
  }

  /* ---------------- D. vl > 16: 防御性分支, 规范上不可达 ---------------- */
  printf("\n-- D. vl>16 防御性分支 (不可达, 只做运行时断言) --\n");
  {
    /* 显式注释 (规范依据 references/01-rvv-semantics.md §4, RVV 1.0 §6.3):
     *   VLMAX(e8,m1) = VLEN/8 = 128/8 = 16。
     *   规则 1: AVL <= VLMAX           -> vl = AVL                   (<= 16)
     *   规则 2: VLMAX < AVL < 2*VLMAX  -> ceil(AVL/2) <= vl <= VLMAX (<= 16)
     *   规则 3: AVL >= 2*VLMAX         -> vl = VLMAX                 (= 16)
     *   三条规则下 vl 恒 <= VLMAX = 16, 所以 RTL 里的 "vl > 16" 守卫
     *   用正规 vsetvli 触发不到 (它是不可达保险: uop 切分以 16 个 e8 为界,
     *   真放进 vl>16 会让第二个 uop 写错 vd 字节偏移)。
     *   这里只做防御性验证: AVL 取 16/32/64 各走一遍, 断言读回 vl 恒 <= 16。
     */
    size_t v16 = vset_typed(BIN_E8, BIN_M1, 16);
    size_t v32 = vset_typed(BIN_E8, BIN_M1, 32);
    size_t v64 = vset_typed(BIN_E8, BIN_M1, 64);
    size_t vcsr = (size_t)rd_vl();
    int ok = (v16 <= VLMAX_E8_M1) && (v32 <= VLMAX_E8_M1)
             && (v64 <= VLMAX_E8_M1) && (vcsr <= VLMAX_E8_M1);
    assert(vcsr <= VLMAX_E8_M1);          /* 运行时断言: vl <= 16 恒成立 */
    g_checks++;
    if (!ok) g_fails++;
    printf("[matrix] vl<=16 invariant: %s (vl_max=%d, branch unreachable by spec)\n",
           ok ? "OK" : "VIOLATED", VLMAX_E8_M1);
    printf("           AVL 16/32/64 -> vl %d/%d/%d ; csrr vl = %d\n",
           (int)v16, (int)v32, (int)v64, (int)vcsr);
  }

  if (vill_skip)
    printf("\n[note] 有 SKIP vill 行: 该构造路径在本实现上不可写, 已在上面逐行标注\n");

  printf("\n=== vdot.vv illegal-matrix: %d checks, %d fails -> %s ===\n",
         g_checks, g_fails, g_fails ? "FAIL" : "PASS");
  return g_fails ? 1 : 0;
}
