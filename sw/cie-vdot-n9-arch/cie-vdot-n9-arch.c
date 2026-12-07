/* n9: vdot.vv 架构不变量与修复回归测试 (M4)
 *
 * 覆盖全部新增架构不变量与 P0 修复项:
 *   1. P0-1a: vstart=4 -> vdot.vv v3,v2,v1 -> 紧接 vadd.vv v4,v1,v2 -> 0 trap, vstart==0, v4 全 16 字节正确
 *   2. P0-1b: vstart=4 -> vdot.vv v3,v2,v1 -> 紧接 vdot.vv v4,v2,v1 -> 0 trap, vstart==0, v4.e32 4 元素全算
 *   3. vstart>=vl 自动清零: vl=4, vstart=8 -> vdot.vv -> vstart==0 且 vd 原样不动
 *   4. P0-2 (vm=0, vd=v0): 0x8020800b -> traps=1, mcause=2, mtval=0x8020800b (且 v0 不被改写)
 *   5. 合法 vm=1, vd=v0: 0x8220800b -> 0 trap 写入 v0, 紧接 vadd.vv v5,v1,v2,v0.t 证明新 v0 掩码生效
 *   6. 源目重叠: vd==vs1 (v1,v2,v1) 与 vd==vs2 (v2,v2,v1), 分别测 vm=1 与 vm=0 (各 4 组)
 *   7. 高寄存器编号: vdot.vv v31,v30,v29 (0x83ee8f8b) 与 v31,v30,v30 (0x83ef0f8b) 测 bit 4
 *   8. mstatus.VS==Off: 清零 mstatus[10:9] -> 0x8220818b 触发 mcause=2, mtval=0x8220818b -> 恢复后正常通过
 *   9. vxsat 保持: csrw vxsat,1 后仍为 1; csrw vxsat,0 后仍为 0
 *
 * 硬规则 4: 自定义向量指令一律用 .word, 不用 .insn r。
 */
#include <am.h>
#include <klib.h>
#include <stdint.h>

#define VLMAX 16
#define NELEM 4

/* vdot.vv vd, vs2, vs1 (funct6=100000, funct3=000, opcode=0x0B) */
#define INS_VDOT_V3_V2_V1_VM1   0x8220818b  /* vd=v3,  vs2=v2,  vs1=v1,  vm=1 */
#define INS_VDOT_V4_V2_V1_VM1   0x8220820b  /* vd=v4,  vs2=v2,  vs1=v1,  vm=1 */
#define INS_VDOT_V0_V2_V1_VM0   0x8020800b  /* vd=v0,  vs2=v2,  vs1=v1,  vm=0 (illegal) */
#define INS_VDOT_V0_V2_V1_VM1   0x8220800b  /* vd=v0,  vs2=v2,  vs1=v1,  vm=1 (legal) */
#define INS_VDOT_V1_V2_V1_VM1   0x8220808b  /* vd=v1,  vs2=v2,  vs1=v1,  vm=1 (vd==vs1) */
#define INS_VDOT_V1_V2_V1_VM0   0x8020808b  /* vd=v1,  vs2=v2,  vs1=v1,  vm=0 (vd==vs1) */
#define INS_VDOT_V2_V2_V1_VM1   0x8220810b  /* vd=v2,  vs2=v2,  vs1=v1,  vm=1 (vd==vs2) */
#define INS_VDOT_V2_V2_V1_VM0   0x8020810b  /* vd=v2,  vs2=v2,  vs1=v1,  vm=0 (vd==vs2) */
#define INS_VDOT_V31_V30_V29_M1 0x83ee8f8b  /* vd=v31, vs2=v30, vs1=v29, vm=1 (bit4=1) */
#define INS_VDOT_V31_V30_V30_M1 0x83ef0f8b  /* vd=v31, vs2=v30, vs1=v30, vm=1 (bit4=1, vs1==vs2) */

static volatile uint64_t t_cause;
static volatile uint64_t t_val;
static volatile uint64_t t_count;

extern void trap_entry(void);

/* 最小 trap 处理: 记录 mcause/mtval/t_count, 跳过当前 4 字节指令, 强制 MPP=M 后 mret */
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
  "  csrr t0, mtval\n"
  "  la t1, t_val\n"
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

static uint8_t S1[16]  __attribute__((aligned(16)));
static uint8_t S2[16]  __attribute__((aligned(16)));
static uint8_t OLD[16] __attribute__((aligned(16)));
static uint8_t ACT[16] __attribute__((aligned(16)));
static uint8_t ACT2[16] __attribute__((aligned(16)));
static uint8_t MSK[16] __attribute__((aligned(16)));

static inline uint32_t rd32(const uint8_t *p, int i)
{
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

static void record_check(const char *tag, int ok)
{
  g_checks++;
  if (!ok) {
    g_fails++;
    printf("  FAIL [%s]\n", tag);
  }
}

static size_t vset_e8(long vl, int vta, int vma)
{
  size_t r = 0;
  if (vta && vma)
    asm volatile("vsetvli %0, %1, e8, m1, ta, ma" : "=r"(r) : "r"(vl) : "memory");
  else if (vta && !vma)
    asm volatile("vsetvli %0, %1, e8, m1, ta, mu" : "=r"(r) : "r"(vl) : "memory");
  else if (!vta && vma)
    asm volatile("vsetvli %0, %1, e8, m1, tu, ma" : "=r"(r) : "r"(vl) : "memory");
  else
    asm volatile("vsetvli %0, %1, e8, m1, tu, mu" : "=r"(r) : "r"(vl) : "memory");
  return r;
}

static void golden_vdot(uint8_t *ref, const uint8_t *old, const uint8_t *vs1, const uint8_t *vs2,
                        size_t vl, int vm, int vta, int vma, uint32_t vstart, uint32_t maskbits)
{
  for (int i = 0; i < 16; i++) ref[i] = old[i];
  if (vstart >= (uint32_t)vl) return;
  uint32_t vlout = ((uint32_t)vl + 3u) / 4u;
  for (uint32_t i = 0; i < 4; i++) {
    if (i * 4u < vstart) continue;
    if (i >= vlout) {
      if (vta) wr32(ref, (int)i, 0xffffffffu);
      continue;
    }
    if (!vm && (((maskbits >> i) & 1u) == 0u)) {
      if (vma) wr32(ref, (int)i, 0xffffffffu);
      continue;
    }
    int32_t acc = 0;
    for (int k = 0; k < 4; k++) {
      acc += s8(vs2, (int)(i * 4u) + k) * s8(vs1, (int)(i * 4u) + k);
    }
    wr32(ref, (int)i, (uint32_t)acc);
  }
}

/* 1. P0-1a: vstart=4 -> vdot.vv v3,v2,v1 -> 紧接 vadd.vv v4,v1,v2 (中间无 csrw vstart) */
static void test_p0_1a(void)
{
  for (int i = 0; i < 16; i++) {
    S1[i] = (uint8_t)(i + 1);
    S2[i] = (uint8_t)(2 * i + 3);
    OLD[i] = (uint8_t)(0xa0 + i);
  }
  uint64_t before = t_count;
  unsigned long vs_after = 999;

  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vle8.v v1, (%0)" :: "r"(S1) : "memory");
  asm volatile("vle8.v v2, (%0)" :: "r"(S2) : "memory");
  asm volatile("vle8.v v3, (%0)" :: "r"(OLD) : "memory");
  asm volatile("vmv.v.x v4, %0" :: "r"((long)0x55) : "memory");

  asm volatile(
    "csrw vstart, 4\n\t"
    ".word 0x8220818b\n\t"
    "vadd.vv v4, v1, v2\n\t"
    "csrr %0, vstart\n\t"
    : "=r"(vs_after)
    :
    : "memory");

  int traps = (int)(t_count - before);
  asm volatile("vse8.v v3, (%0)" :: "r"(ACT) : "memory");
  asm volatile("vse8.v v4, (%0)" :: "r"(ACT2) : "memory");

  uint8_t ref3[16];
  golden_vdot(ref3, OLD, S1, S2, 16, 1, 1, 1, 4, 0xf);

  int v4_ok = 1;
  for (int i = 0; i < 16; i++) {
    if (ACT2[i] != (uint8_t)(S1[i] + S2[i])) v4_ok = 0;
  }
  int v3_ok = 1;
  for (int i = 0; i < 4; i++) {
    if (rd32(ACT, i) != rd32(ref3, i)) v3_ok = 0;
  }

  int ok = (traps == 0) && (vs_after == 0) && v4_ok && v3_ok;
  record_check("P0-1a vstart=4 -> vadd.vv", ok);
  printf("%s P0-1a: traps=%d vstart=%lu v4_ok=%d v3_ok=%d v4[0..3]=%02x,%02x,%02x,%02x\n",
         ok ? "PASS" : "FAIL", traps, vs_after, v4_ok, v3_ok,
         ACT2[0], ACT2[1], ACT2[2], ACT2[3]);
}

/* 2. P0-1b: vstart=4 -> vdot.vv v3,v2,v1 -> 紧接 vdot.vv v4,v2,v1 (中间无 csrw vstart) */
static void test_p0_1b(void)
{
  for (int i = 0; i < 16; i++) {
    S1[i] = (uint8_t)(i + 1);
    S2[i] = (uint8_t)(i + 2);
    OLD[i] = (uint8_t)(0x50 + i);
  }
  uint64_t before = t_count;
  unsigned long vs_after = 999;

  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vle8.v v1, (%0)" :: "r"(S1) : "memory");
  asm volatile("vle8.v v2, (%0)" :: "r"(S2) : "memory");
  asm volatile("vle8.v v3, (%0)" :: "r"(OLD) : "memory");
  asm volatile("vle8.v v4, (%0)" :: "r"(OLD) : "memory");

  asm volatile(
    "csrw vstart, 4\n\t"
    ".word 0x8220818b\n\t"
    ".word 0x8220820b\n\t"
    "csrr %0, vstart\n\t"
    : "=r"(vs_after)
    :
    : "memory");

  int traps = (int)(t_count - before);
  asm volatile("vse8.v v3, (%0)" :: "r"(ACT) : "memory");
  asm volatile("vse8.v v4, (%0)" :: "r"(ACT2) : "memory");

  uint8_t ref3[16], ref4[16];
  golden_vdot(ref3, OLD, S1, S2, 16, 1, 1, 1, 4, 0xf);
  golden_vdot(ref4, OLD, S1, S2, 16, 1, 1, 1, 0, 0xf);

  int v3_ok = 1, v4_ok = 1;
  for (int i = 0; i < 4; i++) {
    if (rd32(ACT, i) != rd32(ref3, i)) v3_ok = 0;
    if (rd32(ACT2, i) != rd32(ref4, i)) v4_ok = 0;
  }

  int ok = (traps == 0) && (vs_after == 0) && v3_ok && v4_ok;
  record_check("P0-1b vstart=4 -> vdot.vv", ok);
  printf("%s P0-1b: traps=%d vstart=%lu v3_ok=%d v4_ok=%d v4=[%08x %08x %08x %08x]\n",
         ok ? "PASS" : "FAIL", traps, vs_after, v3_ok, v4_ok,
         rd32(ACT2, 0), rd32(ACT2, 1), rd32(ACT2, 2), rd32(ACT2, 3));
}

/* 3. vstart >= vl 自动清零且 vd 原样不动 */
static void test_vstart_ge_vl(void)
{
  for (int i = 0; i < 16; i++) {
    S1[i] = (uint8_t)(i + 5);
    S2[i] = (uint8_t)(i + 9);
    OLD[i] = (uint8_t)(0x33 + i * 3);
  }
  uint64_t before = t_count;
  unsigned long vs_after = 999;

  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vle8.v v1, (%0)" :: "r"(S1) : "memory");
  asm volatile("vle8.v v2, (%0)" :: "r"(S2) : "memory");
  asm volatile("vle8.v v3, (%0)" :: "r"(OLD) : "memory");

  (void)vset_e8(4, 1, 1);
  asm volatile(
    "csrw vstart, 8\n\t"
    ".word 0x8220818b\n\t"
    "csrr %0, vstart\n\t"
    : "=r"(vs_after)
    :
    : "memory");

  int traps = (int)(t_count - before);
  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vse8.v v3, (%0)" :: "r"(ACT) : "memory");

  int vd_unchanged = 1;
  for (int i = 0; i < 16; i++) {
    if (ACT[i] != OLD[i]) vd_unchanged = 0;
  }

  int ok = (traps == 0) && (vs_after == 0) && vd_unchanged;
  record_check("vstart>=vl zero & no-write", ok);
  printf("%s vstart>=vl: vl=4 vstart=8 -> traps=%d vstart=%lu vd_unchanged=%d\n",
         ok ? "PASS" : "FAIL", traps, vs_after, vd_unchanged);
}

/* 4. P0-2: vm=0, vd=v0 (0x8020800b) 必触发 mcause=2, mtval=0x8020800b 且不改写 v0 */
static void test_vm0_vd0_illegal(void)
{
  for (int i = 0; i < 16; i++) {
    S1[i] = 1;
    S2[i] = 1;
    OLD[i] = (uint8_t)(0xc0 + i);
  }
  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vle8.v v1, (%0)" :: "r"(S1) : "memory");
  asm volatile("vle8.v v2, (%0)" :: "r"(S2) : "memory");
  asm volatile("vle8.v v0, (%0)" :: "r"(OLD) : "memory");

  t_cause = 0;
  t_val = 0;
  uint64_t before = t_count;
  asm volatile(".word 0x8020800b" ::: "memory");
  int traps = (int)(t_count - before);

  asm volatile("vse8.v v0, (%0)" :: "r"(ACT) : "memory");
  int v0_intact = 1;
  for (int i = 0; i < 16; i++) {
    if (ACT[i] != OLD[i]) v0_intact = 0;
  }

  int ok = (traps == 1) && (t_cause == 2) && (t_val == (uint64_t)INS_VDOT_V0_V2_V1_VM0) && v0_intact;
  record_check("P0-2 vm=0,vd=v0 illegal", ok);
  printf("%s P0-2 (vm=0,vd=v0): traps=%d mcause=%d mtval=0x%08lx v0_intact=%d\n",
         ok ? "PASS" : "FAIL", traps, (int)t_cause, (unsigned long)t_val, v0_intact);
}

/* 5. 合法 vm=1, vd=v0 (0x8220800b) 写入 v0, 紧接 vadd.vv v5, v1, v2, v0.t 验证新 v0 掩码生效 */
static void test_vm1_vd0_legal_and_mask(void)
{
  /* 令 e32[0] = 127*10 + 13*1 = 1283 = 0x00000503 -> v0 掩码位图 = 0x0503 (仅元素 0,1,8,10 激活) */
  for (int i = 0; i < 16; i++) {
    S1[i] = (uint8_t)(i + 1);
    S2[i] = (uint8_t)(i + 2);
    OLD[i] = 0xff;
  }
  S1[0] = 10;  S1[1] = 1;  S1[2] = 0; S1[3] = 0;
  S2[0] = 127; S2[1] = 13; S2[2] = 0; S2[3] = 0;

  uint64_t before = t_count;
  (void)vset_e8(VLMAX, 1, 0); /* ta, mu: vadd.vv masked-off 字节保持原值 0x77 */
  asm volatile("vle8.v v1, (%0)" :: "r"(S1) : "memory");
  asm volatile("vle8.v v2, (%0)" :: "r"(S2) : "memory");
  asm volatile("vle8.v v0, (%0)" :: "r"(OLD) : "memory"); /* 预置全 1, 证明是 vdot 覆写了 v0 */
  asm volatile("vmv.v.x v5, %0" :: "r"((long)0x77) : "memory");

  asm volatile(
    ".word 0x8220800b\n\t"
    "vadd.vv v5, v1, v2, v0.t\n\t"
    ::: "memory");

  int traps = (int)(t_count - before);
  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vse8.v v0, (%0)" :: "r"(ACT) : "memory");
  asm volatile("vse8.v v5, (%0)" :: "r"(ACT2) : "memory");

  uint8_t ref0[16];
  golden_vdot(ref0, OLD, S1, S2, 16, 1, 1, 0, 0, 0xf);
  int v0_ok = (rd32(ACT, 0) == 0x00000503u);
  for (int i = 0; i < 4; i++) {
    if (rd32(ACT, i) != rd32(ref0, i)) v0_ok = 0;
  }

  uint32_t mask16 = 0x0503u;
  int v5_ok = 1;
  for (int i = 0; i < 16; i++) {
    uint8_t exp = ((mask16 >> i) & 1u) ? (uint8_t)(S1[i] + S2[i]) : 0x77u;
    if (ACT2[i] != exp) v5_ok = 0;
  }

  int ok = (traps == 0) && v0_ok && v5_ok;
  record_check("legal vm=1,vd=v0 -> v0.t", ok);
  printf("%s vm=1,vd=v0: traps=%d v0[0]=0x%08x v0_ok=%d v5_ok=%d\n",
         ok ? "PASS" : "FAIL", traps, rd32(ACT, 0), v0_ok, v5_ok);
}

/* 6. 源目重叠: vd==vs1 与 vd==vs2, 分别测 vm=1 与 vm=0 (各 4 组) */
static void run_overlap_case(const char *tag, int is_vd_eq_vs1, int vm,
                             size_t vl, int vta, int vma, uint32_t vstart, uint32_t maskbits)
{
  for (int i = 0; i < 16; i++) {
    S1[i] = (uint8_t)(i * 3 - 20);
    S2[i] = (uint8_t)(i * 5 + 7);
    MSK[i] = 0;
  }
  MSK[0] = (uint8_t)(maskbits & 0xffu);

  const uint8_t *old_ptr = is_vd_eq_vs1 ? S1 : S2;
  uint8_t ref[16];
  golden_vdot(ref, old_ptr, S1, S2, vl, vm, vta, vma, vstart, maskbits);

  uint64_t before = t_count;
  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vle8.v v1, (%0)" :: "r"(S1) : "memory");
  asm volatile("vle8.v v2, (%0)" :: "r"(S2) : "memory");
  asm volatile("vle8.v v0, (%0)" :: "r"(MSK) : "memory");

  (void)vset_e8((long)vl, vta, vma);
  asm volatile("csrw vstart, %0" :: "r"((long)vstart) : "memory");
  if (is_vd_eq_vs1) {
    if (vm) asm volatile(".word 0x8220808b" ::: "memory");
    else    asm volatile(".word 0x8020808b" ::: "memory");
  } else {
    if (vm) asm volatile(".word 0x8220810b" ::: "memory");
    else    asm volatile(".word 0x8020810b" ::: "memory");
  }
  asm volatile("csrw vstart, x0" ::: "memory");

  int traps = (int)(t_count - before);
  (void)vset_e8(VLMAX, 1, 1);
  if (is_vd_eq_vs1) asm volatile("vse8.v v1, (%0)" :: "r"(ACT) : "memory");
  else              asm volatile("vse8.v v2, (%0)" :: "r"(ACT) : "memory");

  int res_ok = 1;
  for (int i = 0; i < 4; i++) {
    if (rd32(ACT, i) != rd32(ref, i)) res_ok = 0;
  }
  int ok = (traps == 0) && res_ok;
  record_check(tag, ok);
  printf("%s %-24s vl=%2d vm=%d ta=%d ma=%d vs=%d msk=%x act=[%08x %08x %08x %08x]\n",
         ok ? "PASS" : "FAIL", tag, (int)vl, vm, vta, vma, (int)vstart, (unsigned)maskbits,
         rd32(ACT, 0), rd32(ACT, 1), rd32(ACT, 2), rd32(ACT, 3));
}

static void test_overlaps(void)
{
  /* vd == vs1, vm = 1 (4 cases) */
  run_overlap_case("vd==vs1 vm=1 vl=16",     1, 1, 16, 1, 1, 0, 0xf);
  run_overlap_case("vd==vs1 vm=1 vl=7 tu",   1, 1,  7, 0, 0, 0, 0xf);
  run_overlap_case("vd==vs1 vm=1 vl=12 ta",  1, 1, 12, 1, 1, 4, 0xf);
  run_overlap_case("vd==vs1 vm=1 vl=4 vs=8", 1, 1,  4, 1, 1, 8, 0xf);
  /* vd == vs1, vm = 0 (4 cases) */
  run_overlap_case("vd==vs1 vm=0 m=5 mu",   1, 0, 16, 1, 0, 0, 0x5);
  run_overlap_case("vd==vs1 vm=0 m=a ma",   1, 0, 16, 0, 1, 0, 0xa);
  run_overlap_case("vd==vs1 vm=0 vl=9 mu",  1, 0,  9, 0, 0, 0, 0x6);
  run_overlap_case("vd==vs1 vm=0 vs=4 ma",  1, 0, 16, 1, 1, 4, 0x9);
  /* vd == vs2, vm = 1 (4 cases) */
  run_overlap_case("vd==vs2 vm=1 vl=16",     0, 1, 16, 1, 1, 0, 0xf);
  run_overlap_case("vd==vs2 vm=1 vl=7 tu",   0, 1,  7, 0, 0, 0, 0xf);
  run_overlap_case("vd==vs2 vm=1 vl=12 ta",  0, 1, 12, 1, 1, 4, 0xf);
  run_overlap_case("vd==vs2 vm=1 vl=4 vs=8", 0, 1,  4, 1, 1, 8, 0xf);
  /* vd == vs2, vm = 0 (4 cases) */
  run_overlap_case("vd==vs2 vm=0 m=5 mu",   0, 0, 16, 1, 0, 0, 0x5);
  run_overlap_case("vd==vs2 vm=0 m=a ma",   0, 0, 16, 0, 1, 0, 0xa);
  run_overlap_case("vd==vs2 vm=0 vl=9 mu",  0, 0,  9, 0, 0, 0, 0x6);
  run_overlap_case("vd==vs2 vm=0 vs=4 ma",  0, 0, 16, 1, 1, 4, 0x9);
}

/* 7. 高寄存器编号 (bit 4 == 1): vdot.vv v31, v30, v29 (0x83ee8f8b) 与 v31, v30, v30 (0x83ef0f8b) */
static void test_high_regs(void)
{
  for (int i = 0; i < 16; i++) {
    S1[i] = (uint8_t)(i + 1);
    S2[i] = (uint8_t)(16 - i);
    OLD[i] = 0x11;
  }

  uint64_t before = t_count;
  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vle8.v v29, (%0)" :: "r"(S1) : "memory");
  asm volatile("vle8.v v30, (%0)" :: "r"(S2) : "memory");
  asm volatile("vle8.v v31, (%0)" :: "r"(OLD) : "memory");
  asm volatile(".word 0x83ee8f8b" ::: "memory");
  int traps1 = (int)(t_count - before);
  asm volatile("vse8.v v31, (%0)" :: "r"(ACT) : "memory");

  uint8_t ref1[16];
  golden_vdot(ref1, OLD, S1, S2, 16, 1, 1, 1, 0, 0xf);
  int ok1 = (traps1 == 0);
  for (int i = 0; i < 4; i++) {
    if (rd32(ACT, i) != rd32(ref1, i)) ok1 = 0;
  }
  record_check("high reg v31,v30,v29", ok1);
  printf("%s high-reg (v31,v30,v29 0x83ee8f8b): traps=%d act=[%08x %08x %08x %08x]\n",
         ok1 ? "PASS" : "FAIL", traps1, rd32(ACT, 0), rd32(ACT, 1), rd32(ACT, 2), rd32(ACT, 3));

  /* 同测 v31, v30, v30 (0x83ef0f8b) 兼测 vs1==vs2 高寄存器 */
  before = t_count;
  asm volatile("vle8.v v31, (%0)" :: "r"(OLD) : "memory");
  asm volatile(".word 0x83ef0f8b" ::: "memory");
  int traps2 = (int)(t_count - before);
  asm volatile("vse8.v v31, (%0)" :: "r"(ACT2) : "memory");

  uint8_t ref2[16];
  golden_vdot(ref2, OLD, S2, S2, 16, 1, 1, 1, 0, 0xf);
  int ok2 = (traps2 == 0);
  for (int i = 0; i < 4; i++) {
    if (rd32(ACT2, i) != rd32(ref2, i)) ok2 = 0;
  }
  record_check("high reg v31,v30,v30", ok2);
  printf("%s high-reg (v31,v30,v30 0x83ef0f8b): traps=%d act=[%08x %08x %08x %08x]\n",
         ok2 ? "PASS" : "FAIL", traps2, rd32(ACT2, 0), rd32(ACT2, 1), rd32(ACT2, 2), rd32(ACT2, 3));
}

/* 8. mstatus.VS == Off -> illegal, 恢复后正常 */
static void test_mstatus_vs_off(void)
{
  for (int i = 0; i < 16; i++) {
    S1[i] = 2;
    S2[i] = 3;
    OLD[i] = 0x22;
  }
  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vle8.v v1, (%0)" :: "r"(S1) : "memory");
  asm volatile("vle8.v v2, (%0)" :: "r"(S2) : "memory");
  asm volatile("vle8.v v3, (%0)" :: "r"(OLD) : "memory");

  unsigned long orig_ms = 0, off_ms = 0;
  asm volatile("csrr %0, mstatus" : "=r"(orig_ms));
  asm volatile("li t0, 0x600\n\tcsrc mstatus, t0" ::: "t0", "memory");
  asm volatile("csrr %0, mstatus" : "=r"(off_ms));

  t_cause = 0;
  t_val = 0;
  uint64_t before = t_count;
  asm volatile(".word 0x8220818b" ::: "memory");
  int traps_off = (int)(t_count - before);
  int ok_off = ((off_ms & 0x600ul) == 0ul) && (traps_off == 1) &&
               (t_cause == 2) && (t_val == (uint64_t)INS_VDOT_V3_V2_V1_VM1);
  record_check("mstatus.VS==Off illegal", ok_off);
  printf("%s mstatus.VS==Off: mstatus_vs=%lu traps=%d mcause=%d mtval=0x%08lx\n",
         ok_off ? "PASS" : "FAIL", (off_ms >> 9) & 3ul, traps_off, (int)t_cause, (unsigned long)t_val);

  /* 恢复 mstatus.VS 为 Dirty (0x600) 并验证后续 vdot.vv 正常通过 */
  asm volatile("li t0, 0x600\n\tcsrs mstatus, t0" ::: "t0", "memory");
  before = t_count;
  (void)vset_e8(VLMAX, 1, 1);
  asm volatile(".word 0x8220818b" ::: "memory");
  int traps_on = (int)(t_count - before);
  asm volatile("vse8.v v3, (%0)" :: "r"(ACT) : "memory");

  uint8_t ref[16];
  golden_vdot(ref, OLD, S1, S2, 16, 1, 1, 1, 0, 0xf);
  int ok_on = (traps_on == 0);
  for (int i = 0; i < 4; i++) {
    if (rd32(ACT, i) != rd32(ref, i)) ok_on = 0;
  }
  record_check("mstatus.VS restored legal", ok_on);
  printf("%s mstatus.VS restored (orig=0x%lx): traps=%d act=[%08x %08x %08x %08x]\n",
         ok_on ? "PASS" : "FAIL", orig_ms, traps_on,
         rd32(ACT, 0), rd32(ACT, 1), rd32(ACT, 2), rd32(ACT, 3));
}

/* 9. vxsat 保持: csrw vxsat, 1 保持 1; csrw vxsat, 0 保持 0 */
static void test_vxsat_preserve(void)
{
  for (int i = 0; i < 16; i++) {
    S1[i] = 0x80; /* -128 */
    S2[i] = 0x80; /* -128 */
    OLD[i] = 0;
  }
  (void)vset_e8(VLMAX, 1, 1);
  asm volatile("vle8.v v1, (%0)" :: "r"(S1) : "memory");
  asm volatile("vle8.v v2, (%0)" :: "r"(S2) : "memory");
  asm volatile("vle8.v v3, (%0)" :: "r"(OLD) : "memory");

  unsigned long vxs1 = 0, vxs0 = 999;
  uint64_t b1 = t_count;
  asm volatile("csrw vxsat, 1" ::: "memory");
  asm volatile(".word 0x8220818b" ::: "memory");
  asm volatile("csrr %0, vxsat" : "=r"(vxs1) :: "memory");
  int tr1 = (int)(t_count - b1);

  uint64_t b0 = t_count;
  asm volatile("csrw vxsat, 0" ::: "memory");
  asm volatile(".word 0x8220818b" ::: "memory");
  asm volatile("csrr %0, vxsat" : "=r"(vxs0) :: "memory");
  int tr0 = (int)(t_count - b0);

  asm volatile("csrw vxsat, 0" ::: "memory");

  int ok1 = (tr1 == 0) && (vxs1 == 1ul);
  int ok0 = (tr0 == 0) && (vxs0 == 0ul);
  record_check("vxsat==1 preserved", ok1);
  record_check("vxsat==0 preserved", ok0);
  printf("%s vxsat preserve: vxsat(1)->%lu (traps=%d), vxsat(0)->%lu (traps=%d)\n",
         (ok1 && ok0) ? "PASS" : "FAIL", vxs1, tr1, vxs0, tr0);
}

int main(void)
{
  asm volatile("la t0, trap_entry\n\tcsrw mtvec, t0" : : : "t0");
  printf("=== n9-arch : vdot.vv 架构不变量与 P0 修复回归 ===\n");

  test_p0_1a();
  test_p0_1b();
  test_vstart_ge_vl();
  test_vm0_vd0_illegal();
  test_vm1_vd0_legal_and_mask();
  test_overlaps();
  test_high_regs();
  test_mstatus_vs_off();
  test_vxsat_preserve();

  printf("=== n9-arch: %d checks, %d fails -> %s ===\n",
         g_checks, g_fails, g_fails ? "FAIL" : "PASS");
  return g_fails ? 1 : 0;
}
