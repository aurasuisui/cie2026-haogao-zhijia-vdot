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

退出码：三个块全部映射成功 = 0；任何一块失败 = 非 0（此时表里的数字不可用）。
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
| 2 | **原生 yosys 0.9**（apt，`/usr/bin/yosys`） | `techmap; opt; abc -liberty sky130.lib; opt; clean; stat` | WASM 版的 ABC 静默失效 |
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
  **不计入**，但在输出表的 `notes` 里逐个列出 —— 不允许悄悄算进面积。
- 口径固定为 `sky130_fd_sc_hd tt_025C_1v80`。换库、换 corner、换 yosys 版本，数字都不可比。
- **只用于同工艺、同工具、同脚本下的相对比较**，不能外推绝对面积，更不能换算 MHz。

### 本轮基线（2026-11-28，`build/rtl` 取自 XiangShan `7b16188`）

| 模块 | cells | 已映射 | 未映射 | 单元种类 | area (um²) |
|---|---|---|---|---|---|
| `Vdot32` | 7344 | 7344 | 0 | 56 | **59619.7** |
| `VIntAdder64b` | 1359 | 1359 | 0 | 52 | **8271.7** |
| `VIntFixpAlu64b` | 14576 | 14214 | **362** | 68 | **78386.4** |

读法（两条限制必须一起说）：

- `VIntFixpAlu64b` 那 362 个未映射 cell 里，**353 个是通用 FF（`$_DFF_P_`）**，它们没有 liberty `area`、不计入 78386.4，
  所以它是**偏低的下界**；`59619.7 / 78386.4 = 76%` 这个比值**偏向 vdot**（分母被低估），
  **不能**读成「vdot 只占 ALU 的 76%」。
- `VIntAdder64b` 是 **64 位宽**加法器，`Vdot32` 的内部加法是 **4 条 19 位链**（合 76 位），两者**不是同宽对比**，
  7.2 倍只能当量级参考。

面积花在哪：`Vdot32` 的前三大贡献是 `xnor2_1`×1496=13103、`xnor3_1`×392=8828、`maj3_1`×838=8388，
合计 30319 um²、占 **51%** —— ABC 把 4 条加法链的进位展开成了 XOR/XNOR/MAJ 结构，
**面积主要在加法链的进位逻辑上，而非乘法器阵列**。

## 5. 已知限制：CLZ_* 未纳入，VIntFixpAlu64b 有 362 个 cell 未映射

`VIntFixpAlu64b` 展开后实例化了 `VIntMisc64b`，
而 `VIntMisc64b` 里又实例化了 8 个 `CLZ_6/7/9/11` 和 1 个 `Adder_chain_rnd`。
这些子模块**这一轮没有加进 read_verilog 的源码列表**，于是它们作为黑盒留在了 netlist 里：

```
362 unmapped = 353 × $_DFF_P_      （展开后的寄存器 / 通用 FF，未被 ABC 映射到 sky130）
             +   8 × CLZ_6/7/9/11  （未纳入的 CLZ 子模块）
             +   1 × Adder_chain_rnd
```

后果：

1. `VIntFixpAlu64b` 的 **78386.4 um² 是偏低的下界**，不是完整面积；
2. 与 `Vdot32` 的 76% 对比因此**偏向 vdot**（对手被低估了）；
3. `$_DFF_P_` 那 353 个是时序元件，本来就不该走 `abc -liberty` 的组合理映射，
   正确做法是换带 FF 的映射流程（如 `dfflibmap` + 相应 liberty），本轮未做。

**这条限制必须跟着数字一起引用**，不能单独把 78386.4 拿去和别的东西比。

## 6. 不要用它说什么

| ❌ 不要说 | 为什么 |
|---|---|
| "Vdot32 面积 59619.7 um²" （不带工艺/corner） | sky130 不是香山的目标工艺，这是同工艺相对量 |
| "能跑到 X GHz" | 没有布局布线、没有 STA、没有 corner |
| "功耗是 Y mW" | 没有翻转率，本轮完全没做功耗 |
| "VIntFixpAlu64b 比 vdot 贵 31%" | 对手有 362 个 cell 没算进去，这个差值不成立 |

## 7. 复现性

- yosys 是确定性的：同一份 RTL、同一版工具、同一个库，连跑两次 `ppa-summary.tsv` 应当逐字节相同。
- 数字依赖三样东西，任一变化都必须重跑并在文档里写明：`build/rtl/` 的来源 commit、
  yosys / yowasp 版本、liberty 的 corner。
- RTL 不在本仓库里：先 `cd $XS_ENV/XiangShan && make verilog`（约 30 分钟），
  `run-ppa.sh` 只消费 `build/rtl/`，不会替你生成。
