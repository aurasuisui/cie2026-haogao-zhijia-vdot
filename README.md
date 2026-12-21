# vdot.vv — 面向边缘 AI 推理的 RISC-V 自定义向量点积指令（CIE 2026 · 香山社区赛道）

> 参赛团队：恶搞之家　|　赛道：CIE-香山社区 RISC-V 应用创新赛道
> 赛题：面向边缘 AI 大语言模型推理的 RISC-V 自定义 vdot 指令设计 —— 基于「香山」昆明湖 V2 处理器架构
> 命题方：北京开源芯片研究院（BOSC）

本仓库是参赛作品的**唯一代码与文档入口**，覆盖赛程要求的三个阶段：

| 阶段 | 交付物 | 位置 |
|---|---|---|
| 阶段一 · 环境部署与向量指令波形分析（15 分） | 环境部署日志、`hello xiangshan` 输出、`vadd.vv` 逐拍波形分析 | [docs/01-环境部署与指令波形分析.md](docs/01-环境部署与指令波形分析.md) |
| 阶段二 · 自定义 `vdot.vv` 指令设计（20 分） | 设计文档、RTL 实现、sky130 PPA 实测、正/负/边界/非法/随机/架构验证 | [docs/02-vdot设计与实现.md](docs/02-vdot设计与实现.md)、[rtl/](rtl/)、[scripts/ppa/](scripts/ppa/) |
| 阶段三 · NEMU 与软硬件协同仿真（25 分） | NEMU 功能模型、NEMU-RTL 协同仿真、基线对比与加速比分析 | [docs/03-协同仿真与性能分析.md](docs/03-协同仿真与性能分析.md)、[nemu/](nemu/)、[sw/](sw/) |

## 指令速览

    vdot.vv vd, vs2, vs1

- **语义**：把 `vs2`/`vs1` 各看作 16 个 `int8`，输出 4 个 `int32`：
  `vd.e32[i] = Σ_{k=0..3} sext8(vs2[4i+k]) × sext8(vs1[4i+k])`，32 位补码回绕、不饱和、不置 `vxsat`。
- **编码**：custom-0（opcode `0x0B`，即 RISC-V 保留给厂商自定义的编码空间）＋ funct6 `100000` ＋ funct3 `000`。
  机器码：`.word 0x8220818b`（`vm=1`）、`.word 0x8020818b`（`vm=0`）（gas 不支持带向量寄存器的 `.insn r`，测试程序统一使用 `.word` 宏）。
- **前置条件与语义边界**：`vtype.vill=0`、`vsew=e8`、`vlmul=m1`、`vl ≤ 16`，且 `vm=0` 时 `vd ≠ v0`；任一不满足在 `DecodeUnit.scala` 译码级触发 illegal instruction（`mtval` 携带指令编码）。当 `vl % 4 != 0` 时对最后一组有效输出无条件读满 4 个源字节（调用方须清零或对齐尾字节）；`vl == 0 && vstart == 0` 时 RTL 与 NEMU 均置脏 `mstatus.VS`。
- **为什么是 custom-0**：不占用 RVV/Zv* 的 funct6 槽位，避免与后续标准扩展冲突（详见设计文档 §2.4）。

## 核心结果速览

- **功能与协同验证**：12 个裸机测试程序（`cie-vdot`、`cie-vdot-ill`、`n1..n6`、`n7-illegal-matrix`、`n7-probe`、`n8-fuzz`、`n9-arch`）在 `emu --diff` 下 **12/12 PASS**（0 ABORT、0 Mismatch）；10 个计数程序合计 **1,993 checks / 0 fails**（含 `n7-illegal-matrix` 39/0、`n8-fuzz` 1,208/0、`n9-arch` 27/0）。
- **性能对比（`N=100`，`perf-n100-v2.log`）**：`vdot` = `54.03 / 7.88` cyc/点积（串行 / 吞吐）；相对最优融合基线 `opt`（`132.97 / 82.72`）**2.46× 串行 / 10.50× 吞吐**，相对 `gat`（`151.96 / 101.42`）**2.81× 串行 / 12.87× 吞吐**（吞吐口径不扣除 `nop_ser`）。
- **门级面积（`sky130_fd_sc_hd tt_025C_1v80`，全部 `0 unmapped`）**：`Vdot32` = **7,344 cells / 59,619.7 µm²**（纯组合，0 FF）；`VIntAdder64b` = **1,359 cells / 8,271.7 µm²**；`VIntFixpAlu64b` = **15,065 cells / 88,651.3 µm²**（通道 `2×` = `177,302.5 µm²`；`Vdot32` 占单实例 **67.3%** / 双实例 **33.6%**，`VIAluFix` 包装层另增 ~130 FF ≈ `2,603 µm²` 及多路选择逻辑）。

## 复现摘要

    # 1) 环境（见 docs/01）
    git clone https://github.com/OpenXiangShan/xs-env && cd xs-env
    sudo -s ./setup-tools.sh && source setup.sh
    source ./env.sh

    # 2) 打补丁 + 构建 + 跑测试（脚本里也可一步步手动执行）
    bash scripts/apply-patches.sh ~/xs-env      # XiangShan 3 补丁+Vdot32.scala + YunSuan 2 文件 + NEMU 补丁
    bash scripts/build-emu.sh    ~/xs-env 16    # ~30 分钟，日志 build/emu-vdot.log
    bash scripts/run-tests.sh    ~/xs-env       # 12 个功能/非法/随机/架构测试（1,993 checks / 0 fails）
    bash scripts/run-tests.sh    ~/xs-env --diff ~/xs-env/NEMU/build/riscv64-nemu-interpreter-so
    bash scripts/reproduce-perf.sh ~/xs-env     # 公平性能重测（~20 分钟，vs opt 2.46× 串行 / 10.50× 吞吐）
    bash scripts/ppa/run-ppa.sh    ~/xs-env     # sky130 门级面积（需先 make verilog；全部 0 unmapped）

    手动等价命令：
    cd $NOOP_HOME && git apply /path/to/rtl/xiangshan-vdot.patch
    cp /path/to/rtl/new/src/main/scala/xiangshan/backend/fu/vector/Vdot32.scala \
       $NOOP_HOME/src/main/scala/xiangshan/backend/fu/vector/Vdot32.scala
    cd $NOOP_HOME/yunsuan && git apply /path/to/rtl/yunsuan-vdot.patch
    cd $NEMU_HOME && git apply /path/to/nemu/nemu-vdot.patch
    cd $NOOP_HOME && make emu -j16
    ./build/emu -i $AM_HOME/apps/cie-vdot/build/cie-vdot-riscv64-xs.bin --no-diff -C 400000

## 目录

    docs/      三阶段文档（Markdown，含图表与逐条源码依据）；docs/pdf/ 为对应 PDF（官网提交版本）
    rtl/       XiangShan 侧改动（xiangshan-vdot.patch + yunsuan-vdot.patch + 新增模块 Vdot32.scala）
    nemu/      NEMU 侧 vdot.vv 实现（nemu-vdot.patch，含 require_vm 与 4 元素写缓冲）
    sw/        测试程序、黄金模型、基线对比程序（cie-vdot / ill / n1..n9-arch / baseline / cie-vdot-perf）
    scripts/   一键复现脚本（apply-patches.sh / build-emu.sh / run-tests.sh / reproduce-perf.sh / ppa/）

## 许可证

本仓库原创部分（文档、测试程序、`Vdot32.scala`、NEMU 实现）采用 **Mulan PSL v2**；修改自香山（OpenXiangShan/XiangShan）与云算（YunSuan）的部分沿用其 Apache-2.0 许可。
