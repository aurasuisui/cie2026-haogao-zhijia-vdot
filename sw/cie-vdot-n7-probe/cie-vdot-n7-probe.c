/* 判别实验: vill=1 时, 标准指令 vadd.vv 是否 trap?
 * 目的: 区分「我们的 vdot 补丁漏洞」与「香山既有行为」
 */
#include <am.h>
#include <klib.h>

static volatile uint64_t t_cause;
static volatile uint64_t t_count;
extern void trap_entry(void);

__asm__(
  ".section .text.trap,\"ax\"\n"
  ".align 2\n"
  ".globl trap_entry\n"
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

static unsigned long rd_vtype(void) { unsigned long v; asm volatile("csrr %0, vtype" : "=r"(v)); return v; }
static unsigned long rd_vl(void)    { unsigned long v; asm volatile("csrr %0, vl" : "=r"(v)); return v; }

static size_t vsetvl_raw(unsigned long vtype_bits, size_t avl)
{
  register long a0 asm("a0") = (long)avl;
  register long a1 asm("a1") = (long)vtype_bits;
  asm volatile("vsetvl a0, a0, a1" : "+r"(a0) : "r"(a1) : "memory");
  return (size_t)a0;
}

int main(void)
{
  asm volatile("la t0, trap_entry\n\tcsrw mtvec, t0" : : : "t0");
  printf("=== vill discriminator: does a STANDARD vector inst also skip trap? ===\n");

  /* 基线: 合法 e8/m1 */
  vsetvl_raw(0, 16);
  printf("baseline vtype=0x%016lx vl=%lu\n", rd_vtype(), rd_vl());

  /* 1) 构造 vill=1 (保留 vsew=100), 然后跑标准 vadd.vv */
  uint64_t b1 = t_count;
  vsetvl_raw(4ul << 3, 16);
  unsigned long vt1 = rd_vtype(); unsigned long vl1 = rd_vl();
  asm volatile("vadd.vv v3, v1, v2" ::: "memory");
  printf("[1] vadd.vv  vill=1? vtype=0x%016lx vill=%d vl=%lu  traps=%d mcause=%d\n",
         vt1, (int)((vt1 >> 63) & 1), vl1, (int)(t_count - b1),
         (int)((t_count - b1) ? t_cause : 0));

  /* 2) 同样条件下跑 vdot.vv */
  uint64_t b2 = t_count;
  vsetvl_raw(4ul << 3, 16);
  unsigned long vt2 = rd_vtype(); unsigned long vl2 = rd_vl();
  asm volatile(".word 0x8220818b" ::: "memory");
  printf("[2] vdot.vv  vill=1? vtype=0x%016lx vill=%d vl=%lu  traps=%d mcause=%d\n",
         vt2, (int)((vt2 >> 63) & 1), vl2, (int)(t_count - b2),
         (int)((t_count - b2) ? t_cause : 0));

  /* 3) 对照: e16/m1 (合法 vtype, vill=0, vl=16) 下标准 vadd.vv 不 trap */
  uint64_t b3 = t_count;
  vsetvl_raw(1ul << 3, 16);
  unsigned long vt3 = rd_vtype(); unsigned long vl3 = rd_vl();
  asm volatile("vadd.vv v3, v1, v2" ::: "memory");
  printf("[3] vadd.vv  e16/m1   vtype=0x%016lx vl=%lu  traps=%d\n", vt3, vl3, (int)(t_count - b3));

  printf("=== done ===\n");
  return 0;
}
