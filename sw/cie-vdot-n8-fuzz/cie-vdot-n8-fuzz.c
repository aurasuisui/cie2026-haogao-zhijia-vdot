/* n8: vdot.vv 随机对拍 (LCG fuzz)
 *
 * 被测指令: vdot.vv vd, vs2, vs1
 *   编码: opcode=0x0B (custom-0), funct6=100000, funct3=000, vm=funct7[0]
 *   机器码: 0x8220818b (vm=1) / 0x8020818b (vm=0), rd=v3, rs1=v1, rs2=v2
 *   语义: vd.e32[i] = sum_{k=0..3} sext8(vs2[4i+k]) * sext8(vs1[4i+k]), 32 位回绕, 无饱和/无 vxsat
 *   前置: vsew=e8, vlmul=m1, vl<=16, vill=0
 *
 * 本程序用自实现 LCG 生成随机配置 (不使用 rand()), 每组随机:
 *   vl in [0,16] / vm in {0,1} / vta in {0,1} / vma in {0,1} / vstart in [0,vl]
 *   / vs1.vs2 的 16 个源字节 / v0 的 4 个掩码位 / vd 的旧值 (16 字节全随机)
 * 然后与内嵌标量黄金模型逐元素比对 (4 个 e32 输出元素 + 48 字节写越界哨兵)。
 *
 * ------------------------------------------------------------------
 * 期望值口径 (7 条, 逐条对过 RTL 与 NEMU 源码, 不是照规范推测):
 *   1) vlout = ceil(vl/4); 只有 i < vlout 的元素参与
 *      NEMU  vcompute_impl.c:1877  const int vlout = ((int)vl->val + 3) / 4
 *      RTL   VIAluFix.scala:378   val vdotOutVl = (outVl +& 3.U) >> 2
 *   2) 每个输出元素恒定读满 4 个源字节, 不按 vl 裁剪最后一组
 *      NEMU  vcompute_impl.c:1891 for (int k = 0; k < 4; k++)  <- 无条件 0..3
 *      RTL   Vdot32.scala:26      (0 until 4).map { k => ... }
 *   3) vstart 是源字节索引: 4i < vstart 的元素保持旧 vd
 *      NEMU  vcompute_impl.c:1879 if ((uint64_t)(i * 4) < vstart->val) continue
 *      RTL   VIAluFix.scala:382   Mux((i * 4).U < outVstart, oldElem, ...)
 *      并且 vstart >= vl 时整条指令不写回:
 *      NEMU  vcompute_impl.c:1876 if (vstart->val < vl->val) { ... }
 *      RTL   VIAluFix.scala:331/395 outVstartGeVl = outVstart >= outVl -> outOldVd
 *   4) vm=0 且 v0[i]==0: vma ? 0xffffffff : 旧 vd
 *      NEMU  vcompute_impl.c:1886 else if (s->vm == 0 && get_mask(0, i) == 0)
 *      RTL   VIAluFix.scala:384   Mux(!outSrcMask(i), Mux(vma, Fill(32,1), oldElem), dotElem)
 *      vm=1 时 v0 被完全忽略 (outSrcMask = allMaskTrue, VecPipedFuncUnit.scala:84)
 *   5) i >= vlout (tail): vta ? 0xffffffff : 旧 vd
 *      NEMU  vcompute_impl.c:1883 if (i >= vlout) { if (!vtype->vta) continue; elem = -1; }
 *      RTL   VIAluFix.scala:383   Mux(i.U >= vdotOutVl, Mux(vta, Fill(32,1), oldElem), ...)
 *   6) 判定优先级 vstart -> tail -> mask (RTL 与 NEMU 同序)
 *   7) 32 位二进制补码回绕, 不饱和, 不置 vxsat
 *      |sum| <= 4*128*128 = 65536, 恒在 int32 内, 所以"回绕"退化为符号扩展;
 *      RTL 用 SInt(32) 直接 pad, NEMU 用 int32_t 累加, 两者一致。
 * ------------------------------------------------------------------
 *
 * 边界覆盖: 随机取值对边界做了偏置 (1/4 概率取 vl=0 或 vl=16,
 * 1/4 概率取 vstart=0、1/4 概率取 vstart=vl), 并在末尾用 8 条覆盖断言
 * 显式检查这些边界与四种 vta/vma 组合、两种 vm 都真的被抽到过。
 *
 * 硬规则 4: 自定义向量指令一律 .word, 不用 .insn r。
 */
#include <am.h>
#include <klib.h>
#include <stdint.h>

/* ---- 随机组数: 本程序的"随机组数"常量 ---- */
#define FUZZ_CASES   200

#define VLMAX        16        /* VLEN=128bit, SEW=e8, LMUL=m1 -> VLMAX = 16 源字节 */
#define VDB          16        /* v3 一个向量寄存器 = 16 字节 */
#define NBYTE        64        /* v3 只占前 16 字节, 其后 48 字节是"写越界"哨兵 */
#define NELEM        4         /* e32 输出元素个数 = 128/32 */

#define INS_VDOT_VM1 0x8220818b
#define INS_VDOT_VM0 0x8020818b

/* Numerical Recipes 32 位 LCG: x <- 1664525*x + 1013904223 (mod 2^32) */
#define LCG_A 1664525u
#define LCG_C 1013904223u

static uint8_t VS1[VDB]   __attribute__((aligned(16)));   /* 源缓冲 A (装入 v2 作 vs2; 乘法可交换) */
static uint8_t VS2[VDB]   __attribute__((aligned(16)));   /* 源缓冲 B (装入 v1 作 vs1; 乘法可交换) */
static uint8_t OLD[NBYTE] __attribute__((aligned(16)));   /* vd 旧值 + 哨兵 */
static uint8_t ACT[NBYTE] __attribute__((aligned(16)));   /* 执行后回读的 vd */
static uint8_t REF[NBYTE] __attribute__((aligned(16)));   /* 黄金模型 */
static uint8_t MSKB[VDB]  __attribute__((aligned(16)));   /* v0 掩码位图 */

static int      g_checks;
static int      g_fails;
static int      g_reported;      /* 已打印的 FAIL 详情条数 (限流) */
static uint32_t g_lcg;           /* LCG 状态 */
static uint32_t g_mask;          /* 本组用例的 v0 bit0..3 */
static size_t   g_vl_seen;       /* vsetvli 实际写回的 vl */

/* ---- 边界/组合覆盖计数 (每个取值各一个计数器, 不用净计数, 免得相互抵消) ---- */
static int cov_vl0, cov_vlmax, cov_vs0, cov_vseqvl;
static int cov_vm0, cov_vm1, cov_ta0, cov_ta1, cov_ma0, cov_ma1;

/* ---------------- 最小 trap 处理 (照 n7 的写法) ----------------
 * 本程序只跑合法配置 (e8/m1/vl<=16/vill=0), 预期 0 次 trap;
 * 一旦进到这里就说明 DUT 行为异常, main 会把 trap 计数判成 FAIL 并打印 mcause。 */
static volatile uint64_t t_cause;
static volatile uint64_t t_count;
extern void trap_entry(void);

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

/* ---------------- LCG (自实现, 不用 rand()) ---------------- */
static void lcg_seed(uint32_t s) { g_lcg = s ? s : 1u; }

static uint32_t lcg_next(void)
{
  g_lcg = g_lcg * LCG_A + LCG_C;
  return g_lcg;
}

/* 取 [0, n) 的均匀值; 丢掉 LCG 的低 16 位 (低位线性相关, 直接用会偏向小值) */
static uint32_t lcg_below(uint32_t n)
{
  return n ? (uint32_t)((lcg_next() >> 16) % n) : 0u;
}

/* vl in [0, VLMAX], 1/4 概率直接取边界 0 或 VLMAX */
static uint32_t pick_vl(void)
{
  switch (lcg_below(4)) {
  case 0:  return 0;
  case 1:  return VLMAX;
  default: return lcg_below(VLMAX + 1);
  }
}

/* vstart in [0, vl], 1/4 概率取 0、1/4 概率取 vl (两个边界) */
static uint32_t pick_vstart(uint32_t vl)
{
  switch (lcg_below(4)) {
  case 0:  return 0;
  case 1:  return vl;
  default: return lcg_below(vl + 1);
  }
}

/* ---------------- 小工具 ---------------- */
static inline uint32_t rd32(const uint8_t *p, int i)
{
  /* 小端: 元素 i 占字节 4i..4i+3 */
  return (uint32_t)p[4 * i] | ((uint32_t)p[4 * i + 1] << 8) |
         ((uint32_t)p[4 * i + 2] << 16) | ((uint32_t)p[4 * i + 3] << 24);
}

static inline void wr32(uint8_t *p, int i, uint32_t v)
{
  p[4 * i]     = (uint8_t)v;
  p[4 * i + 1] = (uint8_t)(v >> 8);
  p[4 * i + 2] = (uint8_t)(v >> 16);
  p[4 * i + 3] = (uint8_t)(v >> 24);
}

static inline int32_t s8(const uint8_t *p, int k) { return (int32_t)(int8_t)p[k]; }

/* ---------------- vsetvli: 四种 vta/vma 组合 ---------------- */
static size_t vset_e8(long vl, int ta, int ma)
{
  size_t r = 0;
  if (ta && ma)
    asm volatile("vsetvli %0, %1, e8, m1, ta, ma" : "=r"(r) : "r"(vl) : "memory");
  else if (ta && !ma)
    asm volatile("vsetvli %0, %1, e8, m1, ta, mu" : "=r"(r) : "r"(vl) : "memory");
  else if (!ta && ma)
    asm volatile("vsetvli %0, %1, e8, m1, tu, ma" : "=r"(r) : "r"(vl) : "memory");
  else
    asm volatile("vsetvli %0, %1, e8, m1, tu, mu" : "=r"(r) : "r"(vl) : "memory");
  return r;
}

/* ---------------- 在 DUT 上执行一次 vdot.vv ---------------- */
static void run_dut(uint32_t vl, int vm, int vta, int vma, uint32_t vstart)
{
  /* 装载阶段: 满 VLMAX 载入, 保证 16 个源字节 / v0 / v3 全部有定义 */
  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vle8.v v1, (%0)" :: "r"(VS2) : "memory");   /* vs1 (= v1, 装入 VS2; 乘法可交换) */
  asm volatile("vle8.v v2, (%0)" :: "r"(VS1) : "memory");   /* vs2 (= v2, 装入 VS1; 乘法可交换) */
  asm volatile("vle8.v v0, (%0)" :: "r"(MSKB) : "memory");  /* v0 掩码位图 */
  asm volatile("vle8.v v3, (%0)" :: "r"(OLD) : "memory");   /* vd 旧值 */

  /* 真正执行时的 vtype / vl / vstart */
  g_vl_seen = vset_e8((long)vl, vta, vma);
  asm volatile("csrw vstart, %0" :: "r"((long)vstart) : "memory");
  if (vm)
    asm volatile(".word 0x8220818b" ::: "memory");          /* vdot.vv v3,v2,v1 vm=1 */
  else
    asm volatile(".word 0x8020818b" ::: "memory");          /* vdot.vv v3,v2,v1 vm=0 */
  asm volatile("csrw vstart, x0" ::: "memory");             /* 归零后回读, 避免污染下一组 */

  /* 恢复满 vl 以便整寄存器回读 */
  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vse8.v v3, (%0)" :: "r"(ACT) : "memory");
  asm volatile("" ::: "memory");
}

/* ---------------- 内嵌标量黄金模型 (架构语义, 见文件头 7 条口径) ---------------- */
static void golden(uint32_t vl, int vm, int vta, int vma, uint32_t vstart)
{
  for (int i = 0; i < NBYTE; i++) REF[i] = OLD[i];   /* 未写回的元素保持 vd 旧值 */

  /* 口径 3 的后半: vstart >= vl -> 整条指令不写回 (含 vl = 0) */
  if (vstart >= vl) return;

  const uint32_t vlout = (vl + 3u) / 4u;             /* 口径 1 */
  for (uint32_t i = 0; i < (uint32_t)NELEM; i++) {
    if (i * 4u < vstart) continue;                   /* 口径 3: 源字节已被处理 -> 旧值 */
    if (i >= vlout) {                                /* 口径 5: tail */
      if (vta) wr32(REF, (int)i, 0xffffffffu);
      continue;
    }
    if (!vm && (((g_mask >> i) & 1u) == 0u)) {       /* 口径 4: masked-off */
      if (vma) wr32(REF, (int)i, 0xffffffffu);
      continue;
    }
    int32_t acc = 0;                                 /* 口径 2: 恒定读满 4 个源字节 */
    for (int k = 0; k < 4; k++) acc += s8(VS1, (int)(i * 4u) + k) * s8(VS2, (int)(i * 4u) + k);
    wr32(REF, (int)i, (uint32_t)acc);                /* 口径 7: 32 位二进制回绕 */
  }
}

/* ---------------- 失败详情 (限流打印, 便于直接抄进问题单) ---------------- */
static void dump_case(int c, uint32_t vl, int vm, int vta, int vma, uint32_t vstart, int traps)
{
  printf("  FAIL c=%d vl=%u vm=%d vta=%d vma=%d vstart=%u mask=0x%x traps=%d mcause=%u vl_seen=%u\n",
         c, (unsigned)vl, vm, vta, vma, (unsigned)vstart, (unsigned)g_mask,
         traps, (unsigned)(traps ? (uint32_t)t_cause : 0u), (unsigned)g_vl_seen);
  printf("       vs1 =");
  for (int i = 0; i < VDB; i++) printf(" %02x", VS1[i]);
  printf("\n       vs2 =");
  for (int i = 0; i < VDB; i++) printf(" %02x", VS2[i]);
  printf("\n       old =");
  for (int i = 0; i < VDB; i++) printf(" %02x", OLD[i]);
  printf("\n");
  for (int i = 0; i < NELEM; i++)
    printf("       elem%d act=%08x exp=%08x\n",
           i, (unsigned)rd32(ACT, i), (unsigned)rd32(REF, i));
}

/* ---------------- 单个随机用例 ---------------- */
static void run_case(int c, uint32_t vl, int vm, int vta, int vma, uint32_t vstart)
{
  /* 哨兵: ACT 的后 48 字节预置成 OLD 的值, 执行后必须原样不动 */
  for (int i = 0; i < NBYTE; i++) ACT[i] = OLD[i];

  const uint64_t trap_base = t_count;
  run_dut(vl, vm, vta, vma, vstart);
  const int traps = (int)(t_count - trap_base);

  golden(vl, vm, vta, vma, vstart);

  int bad = 0;

  /* 检查 1: 本程序只跑合法配置 -> 不该有 trap; 且 vsetvli 必须写回请求的 vl
   * (AVL <= VLMAX 时规范强制 vl = AVL, 这条同时兜住"参数被编译器折叠成 x0"的自伤) */
  g_checks++;
  if (traps != 0 || g_vl_seen != (size_t)vl) {
    bad++;
    if (g_reported < 8) { dump_case(c, vl, vm, vta, vma, vstart, traps); g_reported++; }
  }

  /* 检查 2..5: 4 个 e32 输出元素逐元素比对 */
  for (int i = 0; i < NELEM; i++) {
    g_checks++;
    if (rd32(ACT, i) != rd32(REF, i)) {
      bad++;
      if (g_reported < 8) { dump_case(c, vl, vm, vta, vma, vstart, traps); g_reported++; }
    }
  }

  /* 检查 6: 写越界哨兵 (vse8.v 只应写 ACT[0..15]) */
  g_checks++;
  {
    int guard = 0;
    for (int i = VDB; i < NBYTE; i++) if (ACT[i] != OLD[i]) guard++;
    if (guard) {
      bad++;
      if (g_reported < 8) {
        printf("  FAIL c=%d GUARD: %d guard bytes clobbered\n", c, guard);
        g_reported++;
      }
    }
  }

  g_fails += bad;

  /* 覆盖计数 */
  if (vl == 0)          cov_vl0++;
  if (vl == VLMAX)      cov_vlmax++;
  if (vstart == 0)      cov_vs0++;
  if (vstart == vl)     cov_vseqvl++;
  if (vm == 0)  cov_vm0++; else cov_vm1++;
  if (vta == 0) cov_ta0++; else cov_ta1++;
  if (vma == 0) cov_ma0++; else cov_ma1++;
}

/* 单条覆盖断言 */
static void cov_check(const char *what, int ok)
{
  g_checks++;
  if (!ok) g_fails++;
  printf("  [cov] %-34s %s\n", what, ok ? "OK" : "MISSING");
}

int main(void)
{
  asm volatile("la t0, trap_entry\n\tcsrw mtvec, t0" : : : "t0");

  printf("=== n8-fuzz : vdot.vv LCG 随机对拍 ===\n");
  printf("  cases=%d  vl in [0,%d]  vm in {0,1}  vta/vma in {0,1}  vstart in [0,vl]\n",
         FUZZ_CASES, VLMAX);
  printf("  golden: vd.e32[i] = sum(k=0..3) sext8(vs2[4i+k])*sext8(vs1[4i+k]), 32b wrap\n");

  /* 固定种子: 同一份源码在 NEMU 与 RTL 上跑到完全相同的 200 组配置, 才能对 checks 数 */
  lcg_seed(0x5EED1234u);

  for (int c = 0; c < FUZZ_CASES; c++) {
    /* ---- 1. 随机配置 ---- */
    const uint32_t vl     = pick_vl();
    const int      vm     = (int)lcg_below(2);
    const int      vta    = (int)lcg_below(2);
    const int      vma    = (int)lcg_below(2);
    const uint32_t vstart = pick_vstart(vl);
    g_mask = lcg_next() & 0xFu;                  /* v0 bit0..3 控制 4 个输出元素 */

    /* ---- 2. 随机数据 (源字节 / v0 位图 / vd 旧值 全随机) ---- */
    for (int i = 0; i < VDB; i++) {
      VS1[i] = (uint8_t)(lcg_next() >> 13);
      VS2[i] = (uint8_t)(lcg_next() >> 11);
      OLD[i] = (uint8_t)(lcg_next() >>  7);
      MSKB[i] = 0;
    }
    for (int i = VDB; i < NBYTE; i++) OLD[i] = (uint8_t)(lcg_next() >> 5);
    MSKB[0] = (uint8_t)(g_mask & 0xFFu);         /* 元素 i 的掩码位 = v0 的第 i 位 */

    /* ---- 3. 执行 + 对拍 ---- */
    run_case(c, vl, vm, vta, vma, vstart);

    /* ---- 4. 进度 (每 20 组一行, 控制 UART 输出量) ---- */
    if ((c + 1) % 20 == 0)
      printf("  [progress] %3d/%d cases, %d checks, %d fails\n",
             c + 1, FUZZ_CASES, g_checks, g_fails);
  }

  /* ---- 5. 边界与组合覆盖: 证明随机真的抽到了这些边界 ---- */
  printf("-- coverage --\n");
  cov_check("vl == 0",                       cov_vl0 > 0);
  cov_check("vl == 16 (VLMAX)",              cov_vlmax > 0);
  cov_check("vstart == 0",                   cov_vs0 > 0);
  cov_check("vstart == vl (boundary)",       cov_vseqvl > 0);
  cov_check("vm == 0 (v0 mask used)",        cov_vm0 > 0);
  cov_check("vm == 1 (v0 ignored)",          cov_vm1 > 0);
  cov_check("vta == 0 and vta == 1",         cov_ta0 > 0 && cov_ta1 > 0);
  cov_check("vma == 0 and vma == 1",         cov_ma0 > 0 && cov_ma1 > 0);
  printf("  counts: vl0=%d vlmax=%d vs0=%d vseqvl=%d vm0=%d vm1=%d ta0=%d ta1=%d ma0=%d ma1=%d\n",
         cov_vl0, cov_vlmax, cov_vs0, cov_vseqvl, cov_vm0, cov_vm1,
         cov_ta0, cov_ta1, cov_ma0, cov_ma1);

  printf("=== n8-fuzz vdot.vv: %d checks, %d fails -> %s ===\n",
         g_checks, g_fails, g_fails ? "FAIL" : "PASS");
  return g_fails ? 1 : 0;
}
