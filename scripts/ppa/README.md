# scripts/ppa -- 门级面积（sky130）

把香山 `make verilog` 产出的三个向量运算块的 SystemVerilog 综合到 sky130 标准单元，
按 liberty 的 `area` 求和给出面积（um²），用于**同工艺内相对比较**。

这不是"估算"，是 ABC 真正映射到标准单元后的门级 netlist 统计。但它**也不是签核数据**：
没有布局布线、没有时序收敛、没有功耗，见文末"不要用它说什么"。

## 1. 用法

```bash
# 1) 工艺库（12.8 MB，落在 build/ppa/，不进仓库）
bash scripts/ppa/fetch-lib.sh

# 2) 综合 + 面积表
bash scripts/ppa/run-ppa.sh ~/xs-env        # 参数可省，默认 $HOME/xs-env
```

退出码：三个块全部映射成功且 `unmapped == 0` 时返回 0；任何一块失败或存在未映射 cell 返回非 0（此时表里的数字不可用）。
产物全部落在 `build/ppa/`（`build/` 未被 git 跟踪，不会被误提交）：

| 文件 | 内容 |
|---|---|
| `sky130.lib` | 工艺库缓存（> 10 MB 就跳过下载） |
| `pre_<top>.v` | 第 1 段展平后的 Verilog-2005（在 `work/` 下） |
| `<top>.stage1.log` | 第 1 段日志 |
| `<top>.map.log` | 第 2 段日志，含 `Extracted N gates` 与 `stat` |
| `ppa-summary.tsv` | 最终表（机器可读） |
| `run-ppa.log` | 整轮 stdout 存档 |

## 2. 工具链（三段式，缺一不可）

| 段 | 工具 | 干什么 | 为什么非它不可 |
|---|---|---|---|
| 1 | **yowasp-yosys 0.71**（pip，WASM） | 读 firtool 的 SV → `flatten` → 写 Verilog-2005 | 原生 yosys 0.9 读不了 firtool 1.62 的 SV |
| 2 | **原生 yosys 0.9**（apt，`/usr/bin/yosys`） | `techmap; opt; dfflibmap -liberty sky130.lib; abc -liberty sky130.lib; opt; clean; stat` | WASM 版的 ABC 静默失效 |
| 3 | **python3**（内嵌在 `run-ppa.sh` 的 heredoc 里） | 解析 `stat` 与 liberty，算面积 | — |

工艺库：**sky130_fd_sc_hd tt_025C_1v80**（428 个 cell 带 `area`），
取自 OpenROAD-flow-scripts，URL 写在 `fetch-lib.sh` 里，可用 `SKY130_LIB_URL` 覆盖。

## 3. 三条坑（都是实测踩出来的，照做才不会静默出错）

### 3.1 WASM 版 yowasp 的 ABC 静默失效

```
abc -liberty sky130.lib      # 退出码 0，打印 "Extracted 0 gates"
stat                         # 一个 sky130 cell 都没有
```

**不报错、不失败，只是什么都没映射。** 所以 ABC 必须交给原生 yosys 跑；
`run-ppa.sh` 里显式检查 `Extracted N gates`，N 为空或 0 直接判该块失败。

### 3.2 原生 yosys 0.9 不认 SystemVerilog

直接读 `build/rtl/Vdot32.sv`：

```
Vdot32.sv:97: ERROR: syntax error, unexpected invalid token
```

firtool 生成的是 SV-2017 尺寸强制转换（`16'(...)`），0.9 不认。
必须先用 yowasp 转成 Verilog-2005，再喂给原生 yosys。

### 3.3 yowasp 写文件不能用绝对路径

WASM 沙箱里 `write_verilog /tmp/x.v` 报 `Can't open output file`。
必须先 `cd` 到目标目录，再用相对文件名 —— 脚本里就是
`( cd "$WORK" && yowasp-yosys ... write_verilog -noattr pre_$top.v )`。

> 另外：liberty 里的 cell 名是**带引号**的（`cell ("sky130_fd_sc_hd__nand2_1")`），
> 且整个文件是嵌套大括号结构。面积解析必须**按括号深度配对**，不能拿正则 `\{(.*?)\}`
> 去啃 —— 那会匹配到错误的层级，静默得到 0 个 cell。

## 4. 面积口径

- **area = Σ(count(cell) × liberty.area(cell))**，只统计**真正映射到 sky130 的 cell**，单位 um²。
- 没有 liberty `area` 的 cell（未映射的子模块、`$_DFF_P_` 这类通用 FF）
  **不计入**，在输出表的 `notes` 里逐个列出，且 `run-ppa.sh` 直接置失败返回非 0 —— 不允许悄悄算进面积或带病通过。
- 口径固定为 `sky130_fd_sc_hd tt_025C_1v80`。换库、换 corner、换 yosys 版本，数字都不可比。
- **只用于同工艺、同工具、同脚本下的相对比较**，不能外推绝对面积，更不能换算 MHz。

### 本轮基线（2026-12-08，`build/rtl` 取自 XiangShan `7b16188` + local patch，全部 0 unmapped）

| 模块 | cells | 已映射 | 未映射 | 单元种类 | area (um²) |
|---|---|---|---|---|---|
| `Vdot32` | 7,344 | 7,344 | 0 | 56 | **59,619.7** |
| `VIntAdder64b` | 1,359 | 1,359 | 0 | 52 | **8,271.7** |
| `VIntFixpAlu64b` | 15,065 | 15,065 | 0 | 70 | **88,651.3** |

读法（口径说明）：

- 以上三模块均已补齐全部子模块（含 `Adder_chain_rnd.sv`、`CLZ_6/7/9/11.sv`）并通过 `dfflibmap -liberty sky130.lib` 完成时序单元映射，**`unmapped == 0`**。
- 单个 `Vdot32`（`59,619.7 µm²`）占单个 `VIntFixpAlu64b`（`88,651.3 µm²`）的 **67.3%**，占通道内 2 个 `VIntFixpAlu64b` 合计面积（`177,302.5 µm²`）的 **33.6%**。
- `VIntAdder64b` 是 **64 位宽**加法器，`Vdot32` 的内部加法是 **4 条 19 位链**（合 76 位），两者**不是同宽对比**，
  7.2 倍只能当量级参考。

面积花在哪：`Vdot32` 的前三大贡献是 `xnor2_1`×1496=13103、`xnor3_1`×392=8828、`maj3_1`×838=8388，
合计 30319 um²、占 **51%** —— ABC 把 4 条加法链的进位展开成了 XOR/XNOR/MAJ 结构，
**面积主要在加法链的进位逻辑上，而非乘法器阵列**。

## 5. 口径披露：2× VIntFixpAlu64b 与 VIAluFix 包装层开销

本脚本单独综合 `Vdot32`、`VIntAdder64b` 与 `VIntFixpAlu64b` 三个运算子模块；在将数值用于评估 `VIAluFix` 级开销时，必须同时计入以下两项结构事实：

1. **`VIAluFix` 内实际实例化 2 个 `VIntFixpAlu64b`**：
   香山向量整数 ALU（`VIAluFix`）为 128-bit 向量通道配置了 2 个 64-bit `VIntFixpAlu64b` 实例，合计面积为 **`177,302.5 µm²`**（`2 × 88,651.274 µm² = 177,302.548 µm²`）。与 `Vdot32` 对比同通道基线时应明确标明对比基准是单实例还是双实例。
2. **`Vdot32` 仅测组合点积数据通路，未包含 `VIAluFix` 包装层开销**：
   `Vdot32` 为纯组合逻辑（0 FF），而在 `VIAluFix.scala` 包装层中，为接入香山向量发射/写回流水线额外增加了 **130 个寄存器**（`outVdotRes` 128b + `outIsVdot` 1b + `outIsVdotIllegal` 1b；按 sky130 `dfxtp_1` `20.02 µm²/FF` 估算约 **`2,603 µm²`**）以及 **4×32-bit `vstart`/tail/mask 多路选择逻辑**（组合 mux 面积未单独出表，与 130 FF 一并作为已知未单列项披露）。

## 6. 不要用它说什么

| ❌ 不要说 | 为什么 |
|---|---|
| "Vdot32 面积 59619.7 um²" （不带工艺/corner） | sky130 不是香山的目标工艺，这是同工艺相对量 |
| "能跑到 X GHz" | 没有布局布线、没有 STA、没有 corner |
| "功耗是 Y mW" | 没有翻转率，本轮完全没做功耗 |
| "`Vdot32` 面积就是 `vdot` 在 `VIAluFix` 中的全部增量开销" | `Vdot32` 仅含组合点积数据通路，未计 `VIAluFix.scala` 新增的 130 FF（约 2,603 um²）与 4×32-bit `vstart`/tail/mask 多路选择逻辑 |

## 7. 复现性

- yosys 是确定性的：同一份 RTL、同一版工具、同一个库，连跑两次 `ppa-summary.tsv` 应当逐字节相同。
- 数字依赖三样东西，任一变化都必须重跑并在文档里写明：`build/rtl/` 的来源 commit、
  yosys / yowasp 版本、liberty 的 corner。
- RTL 不在本仓库里：先 `cd $XS_ENV/XiangShan && make verilog`（约 30 分钟），
  `run-ppa.sh` 只消费 `build/rtl/`，不会替你生成。
