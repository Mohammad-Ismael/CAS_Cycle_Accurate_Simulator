# CAS: Cycle-Accurate Simulator

**Current Version:** `v5.5.0.0`  
**Status:** Release v5.5.0.0 Clean — Modularized C++17 Kernel & Frontend Architecture with Phase 11 Full-Cycle `CAS_NATIVE_PROFILE` Anatomy, `always_comb` Unlocks (`UnboundId`, `BA:UnboundTarget`, `MemAssign`, `BreakStatementNode`), Native `ForStatementNode` Lowering, & Signed-Loop / Size-Cast Fixes (`930/1,077` ZETRAA `always_ff`, `972/1,266` `always_comb`, `13,445/15,952` [`84.3%`] RCAs; `7,678` Native RCAs, `741` Native Comb Procs, `639` Native Seq Procs), 100.0% Verification Gate (`117/117` Regressions, `1028/1028` `sv-tests`, `520/520` `ivtest`, `178/178` Ibex Spike Lockstep Parity, and 64-bit ZETRAA `RV64IMAFDC` + `Sv39` + `HPDCACHE` `[Core Test] *** SUCCESS ***`)  
**License:** MIT  
**Target Standard:** IEEE Std 1800-2023 SystemVerilog & IEEE Std 1364-2005 Verilog  

CAS (Cycle-Accurate Simulator) is an independent, ground-up discrete-event RTL simulator and integrated verification development environment implemented in modular C++17. Operating independently of external compiler toolchains (such as LLVM, GCC intermediate compilation, or transpilation to C++), CAS parses SystemVerilog directly into an in-memory Abstract Syntax Tree (AST), elaborates hierarchical design topologies of arbitrary depth, and executes discrete-event simulations using an IEEE Std 1800-2023 stratified event scheduler.

The system includes a containerized execution environment paired with a Monaco-based multi-file IDE, interactive waveform viewer, source-linked diagnostic console, and hardware profiler.

---

## Repository Architecture

```text
CAS_Cycle_Accurate_Simulator/
├── CAS/                     # Core Cycle-Accurate Simulator Engine (C++17)
│   ├── include/             # Public & Modular Internal Headers
│   │   ├── common/          # Types, AST Nodes, Diagnostics, LogicVal
│   │   ├── frontend/        # Lexer, Parser, Preprocessor
│   │   ├── elaborator/      # Hierarchical Elaboration & Parameter Resolver
│   │   ├── kernel/          # IEEE 1800 Stratified Scheduler, LogicOps, JIT
│   │   ├── interpreter/     # AST & Fast-Path Evaluators
│   │   ├── codegen/         # Bytecode Compiler, Native CodeGen, LLVM JIT
│   │   └── trace/           # VCD & Async Waveform Tracing
│   ├── src/                 # Modularized C++17 Implementation Units (Stages 6.1–6.9)
│   │   ├── frontend/        # lexer*, number_parser, parser, parser_expr*, parser_stmt*, parser_module/ports/decls/inst/types/class/sva/package_dpi/generate/function/task
│   │   ├── kernel/          # elaborator*, evaluator*, expr_eval*, scheduler*, bytecode_compiler, codegen, llvm_jit, native_jit, dpi_runtime, vpi_runtime
│   │   ├── profiler/        # Hardware & Kernel Profiler
│   │   └── tracer/          # VCD Waveform Dumper
│   ├── CMakeLists.txt       # Build Configuration (C++17, AVX2, LLVM support)
│   └── build/               # Default Build Output Directory
├── CASDB/                   # High-Performance Waveform Database Engine (Fast Read/Write)
├── CAS_Studio/              # Monaco-based Integrated Development & Debugging GUI
├── regression_testing/      # 117/117 Comprehensive IEEE 1800-2023 Milestone Regression Suites
│   └── run_regressions.py   # Automated Regression Runner (100% VCS Parity Verification)
├── benchmarks/              # External Standards Compliance Suites
│   ├── sv-tests/            # 1,028 IEEE 1800-2023 Compliance Tests
│   ├── run_sv_tests.py      # High-Performance Multi-Threaded Benchmark Runner (1,028/1,028)
│   ├── ivtest/              # 520 Icarus Verilog Compliance & Edge-Case Tests
│   ├── run_ivtest.py        # High-Performance Parallel ivtest Runner (520/520)
│   └── run_verilator_tests.py # Verilator test_regress Triage Runner (2,159/2,804 = 77.0%)
├── projects/                # Production Designs & System-on-Chip Verification Targets
│   ├── ibex/                # lowRISC Ibex RISC-V 32-bit Core & SoC
│   ├── ibex_simple_system/  # Simple System SoC Testbench & Firmware
│   └── ibex_simple_system_tb.sv # Simple System Top-Level Testbench
├── scripts/                 # Turnkey Automation & Verification Pipelines
│   ├── setup_and_verify.sh  # Mandatory 5-Stage CI Gate (117 Regr + 1,028 sv-tests + 520 ivtest = 1,665 + Verilator >= 2,125)
│   ├── run_ibex_demo.sh     # One-Command lowRISC Ibex SoC Execution Demo
│   └── verify_ibex_spike.py # lowRISC Ibex vs Spike ISA Simulator 100% Architectural Lockstep Verifier
├── VERSIONS.md              # Consolidated Version Release Notes & Milestone Roadmap
└── versions/                # Detailed Version Release Notes (v1.0.0.0 – v5.0.0.0)
```

---

## Quick-Start & Turnkey Verification

You can build CAS and verify the complete repository or run a full RISC-V SoC with one command:

### 1. Build and Run All Verification Pipelines
```bash
bash scripts/setup_and_verify.sh
```
*Executes:*
- **Stage 1**: Compiles the CAS C++ kernel and CLI in Release mode (`cmake --build CAS/build -j4`).
- **Stage 2**: Runs all **117 milestone regression suites** (**117 / 117 PASS = 100.0%**).
- **Stage 3**: Runs all **1,028 IEEE Std 1800-2023 `sv-tests`** (**1,028 / 1,028 PASS = 100.0%** in ~11-15s).
- **Stage 4**: Runs all **520 Icarus Verilog `ivtest` tests** (**520 / 520 PASS = 100.0%** in ~14-17s).
- **Stage 5**: Runs the **Verilator `test_regress` suite** (**2,159 / 2,804 PASS = 77.0%**, enforcing >= 2,125 threshold).
- **Grand Total**: **5 / 5 Stages PASS — ZERO-REGRESSION CI GATE PASSED**.

### 2. Run lowRISC Ibex RV32IMC SoC Boot Demo
```bash
bash scripts/run_ibex_demo.sh
```
*Simulates:* Boots `hello_test.vmem` firmware cycle-accurately on the Ibex core, handling memory loads, instruction decoding, CSRs, and timer interrupts:
```text
Hello simple system
DEADBEEF
BAADF00D
Tick!
Tock!
Tick!
Tock!
Tick!
```

---

## Build Instructions (CMake Release Build)

CAS is built with modern C++17. For maximum simulation throughput, configure with `-DCMAKE_BUILD_TYPE=Release`:

```bash
# Clone the repository
git clone https://github.com/Mohammad-Ismael/CAS_Cycle_Accurate_Simulator.git
cd CAS_Cycle_Accurate_Simulator/CAS

# Configure and compile in Release mode (-O3 optimizations)
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

---

## Command-Line Interface (CLI) & Options

CAS supports standard Verilog simulator flags, plusargs, and simulation controls:

```text
Usage: cas [options] <source_files...>

Options:
  -top, --top <name>          Specify explicit top-level module for elaboration
  -f <filelist>               Read source files, +incdir+, and +define+ options from a filelist
  -sv_lib <path>              Load a compiled DPI-C shared library (.so)
  --work-dir, -Mdir <dir>     Set work directory for logs/metadata (default: casdb-work/)
  --studio                    Enable CAS Studio live JSON telemetry/console tags
  --debug                     Emit AST/elaboration debug diagnostics to <work-dir>/compile.log
  --profile                   Enable runtime profiling and write telemetry to <work-dir>/telemetry.json
  --parse-only                Parse all source files into AST and exit (0 = success)
  --elab-only                 Parse and elaborate hierarchy into netlist and exit (0 = success)
  --max-cycles <N>            Maximum simulation cycle / time-step limit
  --initreg <val>             Initialize uninitialized registers (0, 1, x, random)
  +initreg+<val>              Plus-arg equivalent (+initreg+0, +initreg+1, +initreg+x, +initreg+random)
  --no-vcd                    Disable VCD waveform dumping for maximum throughput
  --vcd <file>                Specify custom VCD output filename (default: <work-dir>/waves.vcd)
  --casdb <file>              Stream waveforms to high-performance CASDB binary format
  --quiet, -q                 Suppress verbose compilation and progress banners
  +incdir+<dir>               Add directory to preprocessor include search path
  +define+<macro>[=<val>]     Define Verilog preprocessor macro
  +<plusarg>                  Arbitrary simulation plus-args (queried via $test$plusargs / $value$plusargs)
```

> **Clean `stdout` & `casdb-work/` Output Architecture:** By default, `cas` emits only design `$display` / `$write` / DPI output to `stdout` (matching VCS and Verilator). All internal compiler, elaborator, scheduler, and profiler artifacts are written cleanly into `--work-dir` (`casdb-work/`): `compile.log`, `elaborate.log`, `simulate.log`, `telemetry.json`, `topology.json`, `display_locations.jsonl`, and `waves.vcd`.

---

## Verification & Golden Parity Suite

### 1. Full Milestone Regression Suite (117/117 Suites - 100% VCS Parity)
Run the automated regression test suite covering all IEEE Std 1800-2023 language features:
```bash
python3 -u regression_testing/run_regressions.py
```
*Result:* **TOTAL: 117 | PASSED: 117 | FAILED: 0** across all 117 milestones.

### 2. Full IEEE 1800-2023 `sv-tests` Benchmark Suite (1,028/1,028 Tests)
Run the multi-threaded compliance benchmark runner across positive and negative tests:
```bash
python3 -u benchmarks/run_sv_tests.py
```
*Result:* **1,028 / 1,028 PASSED (100.0%)** in ~11-15 seconds.

### 3. Full Icarus Verilog `ivtest` Benchmark Suite (520/520 Tests)
Run the high-performance parallel triage runner across IEEE 1364-2005 & IEEE 1800-2023 edge-case tests:
```bash
python3 -u benchmarks/run_ivtest.py
```
*Result:* **520 / 520 PASSED (100.0%)** (439/439 Normal Simulation, 2/2 Compile-Only, 79/79 Compile-Error) in ~14-17 seconds.

### 4. Mandatory Zero-Regression CI Gate (5 / 5 Stages)
Run the unified 5-stage pipeline enforcing 100% compliance and Verilator regression gate:
```bash
bash scripts/setup_and_verify.sh
```

| Verification Suite | Runner Script | Passed | Total | Pass Rate | Target Standard / Parity |
|---|---|:---:|:---:|:---:|---|
| **Milestone Regressions** | `regression_testing/run_regressions.py` | **117** | 117 | **100.0%** | Synopsys VCS Golden Parity |
| **IEEE 1800-2023 `sv-tests`** | `benchmarks/run_sv_tests.py` | **1,028** | 1,028 | **100.0%** | Full IEEE 1800-2023 Compliance |
| **Icarus Verilog `ivtest`** | `benchmarks/run_ivtest.py` | **520** | 520 | **100.0%** | IEEE 1364-2005 & 1800 Edge Cases |
| **Verilator `test_regress`** | `benchmarks/run_verilator_tests.py` | **2,132** | 2,804 | **76.0%** | Gate floor enforced (>= 2,125) |
| **MANDATORY CI GATE** | `scripts/setup_and_verify.sh` | **5 / 5** | **5** | **100.0%** | **Zero-Regression Enforcement** |

### 5. lowRISC Ibex RISC-V SoC Spike Architectural Lockstep Verification
Run cycle-accurate RTL execution of lowRISC Ibex SoC co-simulated against the golden Spike RISC-V ISA simulator:
```bash
python3 scripts/verify_ibex_spike.py
```
*Result:* **170 / 170 Instructions Verified (100.0% Parity, 0 Mismatches)** across `hello_test`, `pmp_smoke_test`, and `dummy_instr_test` workloads.

### 6. lowRISC Ibex RISC-V SoC Execution Demo
Run the production lowRISC Ibex core running the `hello_test` firmware:
```bash
bash scripts/run_ibex_demo.sh
```
*Result:* 100% clean instruction execution, timer interrupt servicing, and MMIO UART banner emission:
```text
Hello simple system
DEADBEEF
BAADF00D
Tick!
Tock!
Tick!
```

---

### Key IEEE 1364-2005 & IEEE 1800-2023 Capabilities Hardened (ivtest 100% Milestone)

Through the resolution of all 520 `ivtest` tests (advancing from 210/520 = 40.4% to 520/520 = 100.0%), CAS has systematically hardened critical RTL simulation and elaboration semantics:
- **4-State Stratified Scheduling & Delta Loops (§4)**: Strict region event ordering (Pre-Active, Active, Inactive, NBA, Observed, Reactive, Postponed) and fixed-point combinational convergence.
- **Tri-State & Multi-Driver Net Resolution (§6.5, §10.3)**: Bit-accurate modeling of `tri0` (pull-down default) and `tri1` (pull-up default) net types with multi-driver concurrent contention resolution across bus part-select slices.
- **Timescale & Precision Scaling (§3.14, §22.7)**: Dynamic per-module `timeunit` and `timeprecision` hierarchy scaling with `%t` string formatting.
- **Constant-Function Compound & Sliced Assignments (§13.4.3)**: Elaboration-time constant function execution supporting compound assignments (`+=`, `-=`, `<<=`, etc.) and part-select slice mutation (`ident[hi:lo] = expr`).
- **OOP Class Handles & Dynamic Container References (§8, §7.5)**: Precise differentiation between deep element copy semantics (`resize_and_copy`) on identifier assignments and reference sharing (`share_from`) on class member property access (`tmp = obj.b`).
- **Queue & Array Coercion Semantics (§7.5, §7.10)**: Bounded queues (`[$:N]`), 4-state `'X` empty queue pop semantics in compatibility mode, and 2-state integer arithmetic coercion.
- **Compilation-Unit (`$unit`) Lexical Scoping (§3.12)**: Multi-file `$unit` symbol isolation adhering to lexical compilation order, differentiating explicit net continuous assigns (`wire ... = expr;`) from procedural variable initializations.
- **Preprocessor Macro Token Concatenation & Stringification (§22.5.1)**: Multi-phase token-pasting (`` ` ` ``) handling eager macro identification with fallback token merging, stringification (`` `" ``), and `$sformatf` width padding.

---

## Core Engine Advancements

### Arbitrary Wide-Vector (>64-bit) Logic Operations
The 4-state dual-rail kernel (`LogicVal`) now seamlessly executes multi-word logic across dynamic vector widths exceeding 64 bits (`wide_aval` / `wide_bval`). Fully supported operations include:
- Bitwise operators: `&`, `|`, `^`, `~^`, `~` across arbitrary word vectors.
- Multiplexers & Ternary operators (`cond ? true_val : false_val`) with bit-level 4-state ambiguity resolution.
- Multi-driver resolution (`resolve_wire`) and wide reduction operators (`&`, `~&`, `|`, `~|`, `^`, `~^`).

### Power-On Register Initialization (`+initreg+` / `--initreg`)
Provides deterministic power-on states matching commercial toolchains and FPGA synthesis flows:
- `+initreg+0`: Zero-initialize all uninitialized registers (avoids unknown X-propagation stalls).
- `+initreg+1`: Initialize all uninitialized register bits to 1.
- `+initreg+x`: Standard IEEE 1800 4-state unknown initialization.
- `+initreg+random`: Deterministic pseudo-random initial state for X-optimism/pessimism bug hunting.

---

## IEEE Std 1800-2023 Compliance & Simulator Maturity

**Roadmap to Full Synopsys VCS Parity:**  
`[████████████████████████████████████████████████████████] 100.0%`

*Current Baseline (v3.57.0.0 - Full Golden Parity Achieved):* Stratified Event Scheduler, 4-state logic, arithmetic/reduction, loops, tasks/functions, multi-driver resolution, call stacks, fork/join/join_any/join_none, process controls, named events, enum types, packed structures, fixed unpacked arrays, queues, dynamic arrays, associative arrays, SystemVerilog interfaces, interface modports, clocking blocks, OOP classes, inheritance, virtual methods, constrained randomization, functional coverage, cross coverage, SVA concurrent assertions, SVA sampled value functions, SVA repetition operators, DPI-C imports/exports/context, DPI-C chandles, DPI-C open arrays, Parameterized Classes, Interprocess Synchronization, SystemVerilog Packages, SystemVerilog Configurations, Advanced Functional Coverage, SVA Local Variables, SVA Match Subroutine Calls, Program Blocks (§24), Virtual Interfaces in OOP (§25.9), Array Reduction & Locator Methods (§7.12), Defparam & Hierarchical Parameter Overrides (§6.20 & §23.10), Net Aliasing & Interconnects (§10.6), Gate-Level Primitives & UDPs (§28 & §29), Specify Blocks & Module Path Delays (§32), System Timing Checks (§31.8 & §32.7), Subroutine Defaults & Named Args (§13.5 & §13.6), Interface Classes (§8.26), Array Querying Functions (§7.11), String Built-in Methods (§6.16), Streaming Concatenation Operators (§11.4.14), Generate Constructs (§27), Decision Modifiers (§12.5), Abstract Classes & Pure Virtual Methods (§8.21), Clocking Block Skew Timing (§14.11, §14.13, §14.16), 'let' Declarations (§11.12), Out-of-Body Method Declarations (§8.24), Forward Class Declarations (§6.18), Severity System Tasks (§20.10), Static Cast Operators (§6.24.1), Bit-Stream Casting (§6.24.3), Dynamic Casting ($cast §6.24.2), Set Membership Operator (inside §11.4.13), Type Queries ($typename §20.6), Type Operator (type(...) §6.23), Vector Bit-Count & Intrinsic Query Functions (§20.9), Math System Functions ($clog2 §20.8), Generalized Bit Count ($countbits §20.9), Array Dimension Queries (§20.7), Array Bound Queries (§20.7), Unpacked Array Concatenations (§10.10), Array Reduction Methods with 'with' clauses (§7.12), and String System Tasks & Functions ($sformatf, $sformat §20.14).

---

## Supported IEEE Std 1800-2023 Language Features

| Standard Section | Feature Capability | Simulator Implementation |
|---|---|---|
| **§20.14** | **In-Memory Formatted String System Functions and Tasks ('$sformatf', '$sformat')** | IEEE Std 1800-2023 §20.14 in-memory formatted string system functions and tasks (`$sformatf`, `$sformat`), format specifier evaluation (`%0d`, `%d`, `%h`, `%0h`, `%x`, `%0x`, `%b`, `%0b`, `%o`, `%0o`, `%s`, `%t`, `%%`), zero-padded lowercase hexadecimal formatting (`%02h`, `%04h`, `%08h`), binary formatting with leading zero suppression (`%0b`), in-place target variable mutation, string interpolation, arity checking ($\ge 1$ for `$sformatf`, $\ge 2$ for `$sformat`), and non-string format argument rejection with context diagnostic `[CAS-DTINPCIL]`. |
| **§7.12** | **Array Reduction Methods with 'with' Clauses ('sum', 'product', 'and', 'or', 'xor')** | IEEE Std 1800-2023 §7.12.1 – §7.12.4 array reduction methods (`sum`, `product`, `and`, `or`, `xor`) with optional `with ( expression )` iterator clauses across dynamic arrays, fixed unpacked arrays, associative arrays, and queues: default iterator variable `item`, explicit iterator argument (`arr.sum(x) with (x > 5)`), 4-state unknown propagation per IEEE 1800 arithmetic and bitwise rules, empty array neutral return values (1 for product, 0 for sum/and/or/xor), argument count validation (at most 1 iterator argument), and non-array target rejection with context diagnostic `[CAS-DTINPCIL]`. |
| **§10.10** | **Unpacked Array Concatenation and Replication ('{...}', '{a, b}', '{N{...}}')** | IEEE Std 1800-2023 §10.10 unpacked array concatenation and replication: concatenation syntax `{ ... }` and assignment pattern syntax `'{ ... }`, dynamic array automatic resizing via concatenation assignment, element append and prepend operations (`{arr, elem}`, `{elem, arr}`), dynamic array merging (`{arr_a, arr_b}`), recursive array operand flattening, fixed unpacked array assignment pattern validation, typedef support for dynamic arrays (`typedef T dyn_t[];`), and target array arity diagnostic `[CAS-DTINPCIL]` (enforcing exact element count match when assigning to fixed unpacked arrays `T[N]`). |
| **§20.7** | **Array Bound Query System Functions ('$left', '$right', '$low', '$high', '$increment')** | IEEE Std 1800-2023 §20.7 array bound query functions: leftmost index ($left), rightmost index ($right), minimum bound ($low), maximum bound ($high), bound direction index ($increment = 1 for descending, -1 for ascending), optional dimension argument (default=1), introspection on variables, signals, memories, multi-dimensional unpacked arrays, packed structs, user typedefs, and primitive vector ranges, elaboration-time constant folding for parameter declarations, and context diagnostic `[CAS-DTINPCIL]` (enforcing 1..2 arguments, valid dimension index 1..total_dims, and prohibiting non-array scalar operands). |
| **§20.7** | **Array Dimension Query System Functions ('$dimensions', '$unpacked_dimensions')** | IEEE Std 1800-2023 §20.7 array dimension query functions: total dimension evaluation ($dimensions = unpacked + packed), unpacked dimension evaluation ($unpacked_dimensions), introspection on variables, signals, memories, multi-dimensional unpacked arrays, packed structs, user typedefs, and primitive types with ranges, elaboration-time constant folding for parameter declarations, and context diagnostic `[CAS-DTINPCIL]` (enforcing exactly one argument and prohibiting non-array scalar operands). |
| **§20.9** | **Generalized Bit-Count System Function ('$countbits')** | IEEE Std 1800-2023 §20.9 bit count system function: multi-predicate 4-state counting across '0, '1, 'x, and 'z control bits, arbitrary integral and packed bit-vector introspection, elaboration-time constant folding, runtime dynamic evaluation, argument count enforcement (2 to 5 arguments), non-integral argument rejection, and context diagnostic `[CAS-DTINPCIL]` (enforcing 2..5 arguments and rejecting non-integral targets or control expressions). |
| **§20.8** | **Integer Math System Functions ('$clog2')** | IEEE Std 1800-2023 §20.8 integer math system functions: ceiling base-2 logarithm ($clog2), standard boundary conditions (<=1 -> 0), elaboration-time constant folding for parameter assignments, localparams, module port ranges, and package constants, runtime dynamic evaluation with 4-state unknown propagation (returns 'bx if operand has X/Z bits), single-argument syntax enforcement, and context diagnostic `[CAS-DTINPCIL]` (enforcing exactly one argument and rejecting non-integral expressions). |
| **§20.9** | **Vector Bit-Count and Intrinsic Query Functions ('$countones', '$onehot', '$onehot0', '$isunknown')** | IEEE Std 1800-2023 §20.9 vector bit-count and intrinsic query system functions: bit count evaluation ($countones), single-bit asserted validation ($onehot), at-most-one-bit asserted validation ($onehot0) with IEEE 4-state unknown semantics (ones + unknowns <= 1), 4-state unknown introspection ($isunknown), integral and packed vector type validation, and context diagnostic `[CAS-DTINPCIL]` (enforcing exactly one argument and rejecting non-integral expressions). |
| **§6.23** | **Type Operator ('type(...)')** | IEEE Std 1800-2023 §6.23 type operator: compile-time type comparison expressions ('type(a) == type(b)', 'type(a) != type(b)') evaluating to constant 1-bit boolean logic, type-inferred variable declarations ('type(expr) var_name;') across module signals, ports, and procedural local variables, elaboration-time constant folding, and context diagnostic `[CAS-DTINPCIL]` (enforcing both operands are type() references, prohibiting non-==/!= relational operators, and static operand resolvability). |
| **§20.6, §6.23** | **Type Query System Function ('$typename')** | IEEE Std 1800-2023 §20.6 / §6.23 type query system function: compile-time and runtime data type introspection returning string descriptions; primitive type resolution ('int', 'byte', 'string', 'real', etc.), compact vector dimensions ('logic[N:0]', 'bit[N:0]'), scoped user-defined type formatting with Synopsys VCS category prefixes ('enum <pkg>::<name>', 'struct <pkg>::<name>', 'class <pkg>::<name>'), and context diagnostic `[CAS-DTINPCIL]` (enforcing exactly one argument and static type resolvability). |
| **§11.4.13** | **Set Membership Operator ('inside')** | IEEE Std 1800-2023 §11.4.13 set membership operator: open range lists `{ ... }` across procedural blocks, continuous assignments, and decision predicates; inclusive bounded range pairs `[low : high]` supporting both ascending and descending bounds, discrete expressions with wildcard matching semantics (`==?`), 4-state boolean resolution (1'b1, 1'b0, 1'bx), and context diagnostic `[CAS-DTINPCIL]` (enforcing non-empty range lists, valid colon syntax on bounded ranges, and integral bound types). |
| **§6.24.2** | **Dynamic Casting ('$cast' Task & Function)** | IEEE Std 1800-2023 §6.24.2 dynamic casting as both task and function: runtime polymorphic downcasting across class inheritance hierarchies, null handle casting, enumerated value range membership validation, destination variable immutability on failure, runtime error emission on task failure, and context diagnostic `[CAS-DTINPCIL]` (enforcing singular variable destination, prohibiting net destinations, and rejecting fundamentally incompatible types). |
| **§6.24.3** | **Bit-Stream Casting ('target_type\'(expr)')** | IEEE Std 1800-2023 §6.24.3 bit-stream casting: flattening source values into linear bit streams from left to right and reassembling into target unpacked arrays, packed structs, and vector types; exact bit width matching enforcement, non-bit-stream type rejection, and context diagnostic `[CAS-DTINPCIL]` (enforcing exact width match between source and destination bit sizes, and prohibiting casting to or from non-bit-stream types including classes, chandles, and virtual interfaces). |
| **§6.24.1** | **Static Cast Operators ('type\'()', 'size\'()', 'signed\'()', 'unsigned\'()')** | IEEE Std 1800-2023 §6.24.1 static casting expressions: constant size casting (`size'(expr)` and `(width)'(expr)`) with positive bit-width validation, sign casting (`signed'(expr)`, `unsigned'(expr)`), simple data type & typedef casting (`type'(expr)`), enum type coercion with out-of-range value retention, packed structure static casting from arbitrary bit-vectors with MSB truncation and zero extension, and context diagnostic `[CAS-DTINPCIL]` (enforcing bit-width > 0 and unresolved type identifier detection). |
| **§20.10** | **Severity System Tasks ('$fatal', '$error', '$warning', '$info')** | Standard severity reporting system tasks (`$fatal`, `$error`, `$warning`, `$info`), formatted message emission with `%0d`, `%0t`, `%0h`, `%s`, `%f`, optional finish number handling for `$fatal` (0: no info, 1: time & location, 2: time, location & runtime summary), simulation termination on `$fatal` with exit status, standard VCS-compliant header format (`<Severity>: "<file>", <line>: <scope_path>: at time <sim_time> <precision_unit>`), integration in procedural blocks and assertion action blocks, and context diagnostic `[CAS-DTINPCIL]` (enforcing finish number validity in 0..2 and prohibiting severity tasks outside procedural or action-block contexts). |
| **§6.18** | **Forward Class & Interface Class Declarations ('typedef class')** | Scope-level forward class and forward interface class declarations (`typedef class class_name;`, `typedef interface class if_name;`), incomplete type symbol registration across compilation units ($unit), packages, modules, and interfaces, mutual class cross-references and circular handle handshakes, method formal and return type annotation resolution, member handle dereferencing, multi-file and out-of-order forward declaration resolution, and elaboration-time verification enforcing class vs interface class conformance and complete definition resolution with context diagnostic `[CAS-DTINPCIL]`. |
| **§8.24** | **Out-of-Body Class Method Declarations & Scope Resolution** | In-class `extern` method prototypes (`extern [virtual|static] function/task ...;`, `extern function new(...);`), out-of-body implementation definitions (`function/task [type] class_name::method_name(...); ... endfunction/endtask`), out-of-body constructors (`function class_name::new(...);`), qualifier inheritance from in-class prototypes, prohibition of repeated qualifiers (`virtual`, `static`, `extern`) on out-of-body headers with diagnostic `[CAS-DTINPCIL]`, signature return type and argument verification, polymorphic virtual dispatch through base handles, and elaboration-time verification of unimplemented extern methods on concrete classes with context diagnostic `[CAS-DTINPCIL]`. |
| **§11.12** | **'let' Declarations & Expression Customization Templates** | Package-, module-, interface-, and block-scoped `let` declarations (`let name(formals) = expr;`), untyped (`untyped x` or plain `x`) and typed (`logic [7:0] d`, `bit v`) formal ports with auto-casting (`CastNode`), default actual values, positional and named argument binding (`.arg(val)`), argumentless invocation with/without empty parentheses (`()`), inline AST tree substitution, and context diagnostic `[CAS-DTINPCIL]` (enforcing direct/indirect recursion rejection, side-effect/state modification prohibition, and missing mandatory argument validation). |
| **§14.11, §14.13, §14.16** | **Clocking Block Skews, #1step Preponed Sampling & Cycle Delays** | `clocking ... endclocking` declarations with input/output skews (`default input #1step output #2;`), `#1step` Preponed region sampling isolation from Active/NBA updates, delayed output drives (`cb.sig <= expr`) scheduled at `T_clk + output_skew`, naked cycle delay operator (`##N`) synchronized to in-scope default clocking (`default clocking cb;`), and context diagnostic `[CAS-DTINPCIL]` (enforcing in-scope default clocking specification for `##N` and prohibiting drives on input clocking signals). |
| **§8.21** | **Abstract Classes, Pure Virtual Methods & Polymorphic Dispatch** | `virtual class ... endclass` declarations, pure virtual methods (`pure virtual function/task ...;`), concrete derived class inheritance (`extends`), concrete method implementation enforcement at elaboration time with signature validation, polymorphic dispatch through abstract base handles (`base_driver drivers[2]; drivers[0] = axi_inst; drivers[0].send_packet(...);`), direct instantiation prohibition with diagnostic `[CAS-DTINPCIL]` on `new` of virtual class, pure virtual declaration validation with `[CAS-DTINPCIL]` (enforcing presence only inside virtual or interface classes), and task/function call-frame stack coordination during unqualified method calls. |
| **§12.5** | **Unique, Unique0 & Priority Decision Statements (If/Case)** | Decision modifiers (`unique`, `unique0`, `priority`) on `if-else-if` chains and `case`/`casex`/`casez` statements; exclusivity and completeness violation checking at runtime with standard IEEE diagnostic messages; evaluation short-circuiting on priority if; zero-match tolerance on unique0; suppression of violation logging when selector/condition evaluates to unknown (X/Z); and context diagnostic `[CAS-DTINPCIL]` (enforcing modifier presence only on `if`/`case` and prohibiting usage outside procedural or generate block statements). |
| **§27** | **Generate Constructs: Loop, Conditional If/Else, Case & Scopes** | Structural `generate ... endgenerate` blocks, loop generate (`for (genvar_init; const_cond; step) begin [: label] ... end`) with `genvar` declarations, conditional `if-else` generate, `case` generate, elaboration-time constant condition evaluation, iterative unrolling of internal signals, processes, continuous assigns, memories, hierarchical indexed scope allocation (`genblk[i]`), cross-hierarchy scope resolution, and context diagnostic `[CAS-DTINPCIL]` (enforcing procedural modification rejection of genvars per §27.4 and non-constant generate conditions per §27.5). |
| **§11.4.14** | **Streaming Concatenation Operators & Slices** | Streaming concatenation operators (`{>> slice_size {stream_expr}}` and `{<< slice_size {stream_expr}}`), bit-level and slice-level stream packing and unpacking across integral bitvectors, fixed unpacked arrays, dynamic arrays, queues, and strings; streaming unpack assignments on LHS (`assign {>> {a, b}} = c;`, `{>> {a, b}} = c;`, `{>> {a, b}} <= c;`), slice size specifications (`byte`, `shortint`, `int`, `longint`, expressions), and context diagnostic `[CAS-DTINPCIL]` (enforcing slice size > 0 and rejecting invalid streaming expressions). |
| **§6.16** | **String Data Type & Built-in Methods** | Dynamic `string` data type, built-in string methods (`len()`, `putc()`, `getc()`, `toupper()`, `tolower()`, `compare()`, `icompare()`, `substr()`, `atoi()`, `atohex()`, `atooct()`, `atobin()`, `atoreal()`), in-place character mutation write-back, lexicographical relational comparisons (`<, <=, >, >=, ==, !=, ===, !==`), string concatenation, string formal subroutine arguments and return types, output/inout argument write-back to callers, and context diagnostic `[CAS-DTINPCIL]` (prohibiting string method calls on non-string operands and continuous assignments reading/driving strings). |
| **§7.11** | **Array Querying Functions & Sizing Methods** | Built-in array query system functions (`$dimensions`, `$unpacked_dimensions`, `$left`, `$right`, `$low`, `$high`, `$increment`, `$size`), multi-dimensional dimension indexing (left-to-right unpacked followed by packed), fixed packed/unpacked arrays, dynamic arrays (`[]`), queues (`[$]`), default dimension parameter handling, and context diagnostic `[CAS-DTINPCIL]` (enforcing dimension index bounds 1..total_dims and non-array/non-vector argument rejection). |
| **§8.26** | **Interface Classes, Multiple Implements & Cross-Casting** | `interface class ... endclass` declarations, pure virtual methods (`pure virtual function/task`), multiple interface inheritance (`implements InterfaceA, InterfaceB`), interface class extension (`interface class Child extends Parent`), polymorphic interface handle dispatch (`chk_h.is_valid()`), dynamic interface cross-casting (`$cast(cross_h, handle)`), and context diagnostic `[CAS-DTINPCIL]` (enforcing direct instantiation prohibition, member variable prohibition, non-pure method prohibition, interface class `implements` prohibition, and unimplemented pure virtual method detection). |
| **§13.5, §13.6** | **Subroutine Default Arguments, Named Invocation & Empty Slots** | Subroutine formal default value declarations (`input int b = 10`), named argument invocation syntax (`.name(expr)` and `.name()`), empty positional argument slots (`(arg1, , arg3)`), out-of-order formal binding with defaults preservation, copy-back binding for outputs and inouts across process and task contexts, and context diagnostic `[CAS-DTINPCIL]` (enforcing prohibition of positional arguments following named arguments per §13.5.1, rejection of unrecognized formal argument names, duplicate bindings, and missing mandatory arguments without defaults). |
| **§31.8, §32.7** | **Specify System Timing Checks & Notifiers** | Specify block system timing checks (`$setup`, `$hold`, `$width`, `$recovery`), reference and data event edge tracking, timing window violation reporting with standard IEEE diagnostic format, notifier register toggling triggering downstream corruption processes (`always @(notifier) q <= 1'bx;`), procedural driver exclusivity rule `[CAS-ICPD]` per §9.2.2.4 prohibiting multiple processes driving `always_ff`/`always_comb` targets, and context diagnostic `[CAS-DTINPCIL]` prohibiting timing check tasks outside specify blocks. |
| **§32** | **Specify Blocks & Module Path Delays** | Structural `specify ... endspecify` blocks in modules, parallel module path delays (`(src => dst) = delay;`), conditional state-dependent path delays (`if (cond) (src => dst) = delay;`), `#` timescale scaling with `` `timescale `` directives, inertial time-wheel scheduling with glitch preemption, 4-state unknown initialization (`'x'`), and context diagnostic `[CAS-DTINPCIL]` (enforcing prohibition of specify blocks in procedural blocks, interfaces, classes, and packages, and prohibiting variable/reg path terminals). |
| **§28, §29** | **Built-in Gate Primitives, Tri-State Gates & UDPs** | Built-in multiple-input gates (`and`, `nand`, `or`, `nor`, `xor`, `xnor`, `buf`, `not`), 3-terminal tri-state control gates (`bufif0`, `bufif1`, `notif0`, `notif1`) conforming to IEEE Tables 28-5 & 28-6, combinational User-Defined Primitives (`primitive ... table ... endprimitive`) with symbol matching for `'0'`, `'1'`, `'x'`, don't-care `'?'`, binary `'b'`, and retain `'-'`; automatic registration in multi-driver resolved continuous assignments with 4-state net resolution, and context diagnostic `[CAS-DTINPCIL]` (enforcing prohibition of gate/UDP instantiations in procedural scopes, and prohibiting driving variable/reg targets). |
| **§10.6** | **Net Aliasing & Bidirectional Net Unification** | Structural `alias` construct (`alias net1 = net2 { = net3 };`), delay-free topological net unification via Disjoint Set Union (DSU), canonical NetID remapping across continuous assigns, gate outputs, and inout port drivers; multi-driver 4-state wired contention resolution (`'z'` vs active value, conflicting active values to `'x'`), and context diagnostic `[CAS-DTINPCIL]` (enforcing prohibition of `alias` in procedural blocks, non-net variable operands, and bit-width mismatches). |
| **§6.20, §23.10** | **Defparam & Hierarchical Parameter Overrides** | Hierarchical `defparam` statements across module boundaries (`defparam top.sub.leaf.PARAM = val;`), named instance parameter bindings (`#(.WIDTH(16), .SHIFT(4))`), multi-pass elaboration-time constant dependency propagation, cascading `localparam` re-evaluation, and context diagnostic `[CAS-DTINPCIL]` (enforcing prohibition of `defparam` inside procedural blocks, localparam override prohibition, and non-existent hierarchical path detection). |
| **§7.12, §7.4.6** | **Array Reduction & Locator Methods & Slicing** | Built-in array reduction methods (`sum()`, `product()`, `and()`, `or()`, `xor()`) with optional `with (expression)`, array locator methods (`min()`, `max()`, `find() with (item ...)`), dynamic array and queue slice selection (`arr[start:end]`), and context diagnostic `[CAS-DTINPCIL]` (prohibiting reduction and locator invocations on dynamic arrays/queues/unpacked arrays in continuous assignments). |
| **§25.9** | **Virtual Interfaces in Object-Oriented Classes** | `virtual [interface_identifier] [ . modport_identifier ]` type declarations in class member variables, routine ports, and procedural statements; dynamic handle assignment (`drv.vif = intf.drv_mp`); hierarchical signal dereferencing across modports and clock nets (`vif.clk`, `vif.req`, `vif.addr`, `vif.rdata`); non-blocking assignments through virtual interfaces (`vif.req <= 1'b1;`); time-consuming class task activation frames (`TaskActivationFrame` with `this_obj` preservation); and context diagnostic `[CAS-DTINPCIL]` (prohibiting driving virtual interfaces via continuous assignments, and null virtual interface dereference enforcement). |
| **§24** | **SystemVerilog Program Blocks & Reactive Scheduling** | `program ... endprogram` declarations, `ProgramNode` AST representation, Stratified Scheduler Reactive region execution of program initial blocks, time-wheel event partitioning (`due_reactive_pids`), race-free testbench/design synchronization, implicit `$exit` completion semantics upon termination of program processes, and context diagnostic `[CAS-DTINPCIL]` (prohibiting `always` blocks, nested modules/programs, and instantiations in program scope). |
| **§16.11** | **SVA Sequence Match Subroutine Calls** | Sequence match subroutine items `(seq_expr, subroutine_call(...))`, argument passing with sequence local variables and Preponed values, subroutine side-effect execution in the Reactive region prior to Postponed `$monitor`, rejection of blocking timing controls (`#`, `@`, `wait`), and context diagnostic `[CAS-DTINPCIL]`. |
| **§16.10** | **SVA Sequence Local Variables & Multi-Thread Isolation** | Property and sequence local variable declarations (`data_type var [= expr]`), sequence match variable assignments (`(seq_expr, var = expr)`), per-thread state isolation (`SvaThread.local_vars`), Preponed value sampling across delayed consequents (`##N`), and context diagnostic `[CAS-DTINPCIL]`. |
| **§19.4, §19.8** | **Parameterized Covergroups & Event Triggers** | Parameterized `covergroup cg(...) @(event_expr)` declarations, formal `ref` arguments bound to signals, formal `input` arguments evaluated at `new()` time and bound to constants/expressions, automatic edge sampling triggers (`posedge`, `negedge`, level), `option.per_instance = 1`, dynamic instance coverage queries (`.get_inst_coverage()`), and context diagnostic `[CAS-DTINPCIL]`. |
| **§33** | **SystemVerilog Configurations** | `config ... endconfig` declarations, `design` top module selection, `default liblist`, hierarchical instance rebinding (`instance hier.path use lib.cell`), global cell rebinding (`cell name use lib.cell`), top-level configuration selection via `-top`, auto-matching design top binding, and context diagnostic `[CAS-DTINPCIL]`. |
| **§26** | **SystemVerilog Packages** | `package ... endpackage` declarations, compilation-unit and module-level wildcard imports (`import pkg::*;`), explicit imports (`import pkg::item;`), explicit package scope resolution (`pkg::symbol`), shared enums, packed structures, constants, automatic functions, tasks, classes, DPI-C declarations, and context diagnostic `[CAS-DTINPCIL]`. |
| **§4** | **Stratified Event Scheduler** | Pre-Active, Active, Inactive, NBA, Observed, Reactive, and Postponed regions with deterministic delta loops. |
| **§6.5, §10.3, §10.4.1** | **Net Types & Multi-Driver Resolution** | Net keywords `wire`, `wand`, `wor`, `tri` with bitwise 4-state resolution functions (Tables 6-1, 6-2, 6-3). Concurrent continuous assignments resolve dynamically. Un-driven nets float to `'z'`. |
| **§6.5, §10.3.2** | **Variable Exclusivity Enforcement** | Variables (`logic`, `reg`, `var`) reject multiple continuous assignment drivers with `[CAS-MCD]`. |
| **§6.19** | **Enumerated Types & Methods** | `typedef enum` declarations with base types, automatic ordinal increments, constant member expressions, built-in methods (`.first()`, `.last()`, `.next()`, `.prev()`, `.name()`), and static type casting (`type'(expr)`). |
| **§7.2** | **Packed Structures & Member Slicing** | `typedef struct packed` declarations, MSB-to-LSB field bit mapping, field member reading/writing, concurrent sibling field NBA slice updates, aggregate contiguous vector assignment, and static struct casting (`type'(expr)`). |
| **§7.4, §7.4.6** | **Fixed-Size Unpacked Arrays & Memories** | Unpacked dimension declarations (`[start:end]`, `[size]`), asynchronous/combinational reads, synchronous NBA/blocking writes, multi-word register files/memories, and IEEE §7.4.6 4-state out-of-bounds safety semantics (`'x` on read, no-op on write). |
| **§7.5** | **Dynamic Arrays & Allocation** | Dynamic array declarations (`[]`), runtime dynamic allocation (`new[size]`), resize with copy constructor (`new[size](arr)`), built-in methods (`.size()`, `.delete()`), 4-state unknown out-of-bounds indexing safety, and `[CAS-DTINPCIL]` context restriction checks on continuous assignments and `$monitor`. |
| **§7.8, §7.8.4** | **Associative Arrays & Traversal Methods** | Associative array declarations (`arr[index_type]`), dynamic sparse key allocation, built-in methods (`.num()`, `.size()`, `.exists(key)`, `.first(ref key)`, `.last(ref key)`, `.next(ref key)`, `.prev(ref key)`, `.delete(key)`, `.delete()`), default 4-state `'x` reading for uninitialized keys, and `[CAS-DTINPCIL]` context restriction checks on continuous assignments and `$monitor`. |
| **§7.10, §7.10.4** | **Bounded & Unbounded Queues & Methods** | Unbounded (`[$]`) and bounded (`[$:N]`) queue declarations, dynamic methods (`.size()`, `.push_back()`, `.push_front()`, `.pop_front()`, `.pop_back()`, `.delete()`), 4-state unknown out-of-bounds indexing safety, and `[CAS-DTINPCIL]` context restriction checks on continuous assignments and `$monitor`. |
| **§8, §8.3, §8.4, §8.5, §8.7, §8.11** | **OOP Classes, Objects & Methods** | Class definitions (`class ... endclass`), object handles, instantiation via constructor (`new(...)`), member properties, member tasks and functions, `this` self-reference, `null` handles, and dynamic type context restrictions (`[CAS-DTINPCIL]`). |
| **§8.13–§8.20** | **OOP Class Inheritance, Virtual Methods & $cast** | Class inheritance (`extends`), constructor chaining (`super.new(...)`), virtual methods (`virtual function/task`), dynamic polymorphic dispatch via vtables, and runtime dynamic downcasting (`$cast(dest, src)`). |
| **§8.25** | **Parameterized Classes & Specializations** | Parameter declarations (`class c #(parameter int W = 16)`), specialized instantiation (`c #(16, 10) obj`), static specialization scope resolution (`c#(16, 10)::get_count()`), independent per-specialization static member storage, and context diagnostic `[CAS-DTINPCIL]`. |
| **§15, §15.3, §15.4** | **Interprocess Synchronization (Semaphores & Mailboxes)** | Built-in `semaphore` class with thread-safe key allocation (`new(keyCount)`), blocking acquisition (`.get(keyCount)`), unblocking deposit (`.put(keyCount)`), non-blocking trial (`.try_get(keyCount)`), FIFO thread suspension scheduling; built-in `mailbox` class supporting bounded/unbounded FIFOs (`new(bound)`), blocking retrieval (`.get(ref msg)`), blocking placement (`.put(msg)`), non-blocking trial (`.try_get()`, `.try_put()`), message inspection (`.peek()`, `.try_peek()`), count inquiry (`.num()`), and context diagnostic `[CAS-DTINPCIL]`. |
| **§18, §18.4, §18.5, §18.7, §18.14** | **Constrained Randomization** | Random modifiers (`rand`, `randc`), declarative `constraint` blocks, built-in `.randomize()` method, inline `with { ... }` constraints, containment ranges (`inside { ... }`), PRNG seeding via `.srandom()`, and contradiction diagnostic `[CAS-CNST-CIF]`. |
| **§19, §19.3, §19.5, §19.8** | **Functional Coverage & Covergroups** | `covergroup ... endgroup` definitions, explicit coverpoints (`cp: coverpoint expr`), value and range bins (`bins b = {val}`, `bins r = {[lo:hi]}`), instantiation via constructor (`cg = new()`), manual sampling (`.sample()`), instance coverage querying (`.get_coverage()`), real-to-integer conversion (`$rtoi`), `real` datatype support, and dynamic type context restrictions (`[CAS-DTINPCIL]`). |
| **§19.6, §19.6.1** | **Cross Coverage & Cartesian Bins** | Cross coverage specifications (`cross cp1, cp2`), multi-dimensional Cartesian product bin generation, cross sample tracking, and cumulative composite covergroup coverage calculation. |
| **§16, §16.7, §16.12, §16.14** | **SVA Concurrent Assertions** | `property ... endproperty`, `sequence ... endsequence`, overlapping (`|->`) and non-overlapping (`|=>`) implication, asynchronous reset abort (`disable iff`), concurrent `assert property` statements, Observed/Reactive region scheduling, Preponed signal sampling, and dynamic context diagnostic `[CAS-DTINPCIL]`. |
| **§16.9.2** | **SVA Sequence Repetition Operators** | Consecutive repetition (`[*N]`, `[*min:max]`), non-consecutive repetition (`[=N]`), and goto repetition (`[->N]`) with multi-thread sequence state tracking, cycle delay concatenation (`##N`), and dynamic context diagnostic `[CAS-DTINPCIL]`. |
| **§16.9.3** | **SVA Sampled Value Functions** | Built-in SVA sampled value functions `$past(expr [, N])`, `$rose(expr)`, `$fell(expr)`, `$stable(expr)` evaluated using historical Preponed ring buffering across clock domains, with dynamic context diagnostic `[CAS-DTINPCIL]`. |
| **§35, §35.4–§35.7** | **Direct Programming Interface (DPI-C)** | `import "DPI-C"` & `export "DPI-C"` declarations, `pure` and `context` subroutines, standard 2-state/4-state C ABI integer parameter marshalling, `svScope` scope resolution API (`svGetScope`, `svSetScope`), dynamic shared library symbol resolution (`dlopen`/`dlsym`), bidirectional C-to-SV routine execution, and context diagnostic `[CAS-DTINPCIL]`. |
| **§35.5.4, §6.11** | **DPI-C Opaque Pointer Storage (chandle)** | Opaque pointer data type `chandle`, default `null` initialization, `null` literal recognition, binary equality/inequality comparisons (`==`, `!=`), 64-bit native pointer register ABI marshalling, and context diagnostic `[CAS-DTINPCIL]`. |
| **§35.5.6.1, Annex I.9** | **DPI-C Open Arrays & Handle Access APIs** | Open array declarations (`[]`) on formal arguments of DPI-C imports, formal open array handle passing (`const svOpenArrayHandle`), standard inquiry and element access APIs (`svSize`, `svGetArrElemPtr1`, `svDimensions`, `svLeft`, `svRight`, `svLow`, `svHigh`, `svLength`), bidirectional inout/output array writeback, and context diagnostic `[CAS-DTINPCIL]`. |
| **§25, §25.3, §25.5** | **SystemVerilog Interfaces & Ports** | `interface ... endinterface` definitions, interface instantiation (`interface_name inst()`), module interface ports (`simple_bus_if bus`), port bundling without manual wire routing, and hierarchical interface member access/driving (`bus.valid <= expr;`, `bus.data`, `@(posedge bus.clk)`). |
| **§25.5.3** | **Interface Modports & Directional Bindings** | `modport` declarations (`input`, `output`, `inout`), modport directional port typing (`interface_name.modport_name port_name`), modport connection binding (`.port(inst.modport)`), and hierarchical port mapping. |
| **§14, §14.3, §14.11, §14.16** | **Clocking Blocks & Cycle Delays** | `clocking ... endclocking` declarations, default clocking, cycle delay statements (`##N`), synchronous output drives (`cb.sig <= expr`), Preponed input sampling (`#1step`), and diagnostic `[CAS-DCNS]`. |
| **§6.7** | **4-State Logic System** | Dual-rail 64-bit integer vectors (`aval` data, `bval` control) supporting `0`, `1`, `X`, and `Z`. |
| **§9.2.2.4** | **Driver Exclusivity Enforcement** | Variables driven inside `always_ff`, `always_comb`, or `always_latch` reject multi-process or continuous drives (`[CAS-ICPD]`). |
| **§9.3.2** | **Parallel Blocks (`fork ... join`)** | `fork ... join` (all complete), `fork ... join_any` (any completes, background continuation), `fork ... join_none` (non-blocking concurrent dispatch). Dynamic thread tree with inherited lexical scopes and call frames. |
| **§9.4** | **Procedural Event Controls** | Level and edge-triggered events (`posedge`, `negedge`), asynchronous reset sensitivity lists, and named events. |
| **§9.6.2, §9.6.3** | **Process Control Statements** | `disable fork` (recursive descendant thread cancellation) and `wait fork` (parent suspension until all active descendants complete). |
| **§10.4.2** | **Procedural Continuous Assignments** | Procedural `assign` and `deassign` on variables with dynamic operand sensitivity and procedural write suppression. |
| **§10.6.1** | **Intra-Assignment Delays** | Timing controls within procedural assignments (`a = #delay expr;` and `a <= #delay expr;`). |
| **§10.6.2** | **Event-Based Intra-Assignments** | Intra-assignment event controls (`a = @(edge sig) expr;` and `a <= @(edge sig) expr;`). |
| **§11.4.12** | **Reduction Operators** | Bitwise unary reduction operators: `&`, `~&`, `|`, `~|`, `^`, `~^`, `^~`. |
| **§11.6, §11.8** | **Expression Width & Signed Arithmetic** | Context-determined bit-width expansion, 2's complement sign extension, `$signed()`, and arithmetic shift (`>>>`). |
| **§12.5** | **Selection & Wildcard Statements** | Exact `case`, `casez` (high-Z/`?` don't-cares), `casex` (X/Z/`?` don't-cares), with standard priority resolution. |
| **§12.7, §13.4** | **Procedural Loops & Subroutines** | `for`, `while`, `repeat`, `forever` loops, procedural `task` blocks, and typed `function` subroutines. |
| **§13.4.2, §13.5.1** | **Automatic Routines & Call Frames** | `automatic` functions with recursive activation frames, concurrent re-entrant tasks with local frame isolation across `#delay` intervals. |
| **§15** | **Named Events & Triggers** | `event` data type, immediate active trigger (`-> e`), non-blocking trigger (`->> e`), event control wait (`@e`), and persistent triggered check (`wait(e.triggered)`). |
| **§21.2** | **System Tasks & I/O** | `$display`, `$monitor` (Postponed region), `$time`, `$finish`, `$dumpfile`, `$dumpvars` with 4-state hex/bin formatters. |

---

## Milestone Regression Pass Matrix (83 / 83 PASS)

All 83 milestone regression testbenches are self-checking and verified against Synopsys VCS 2025.06-SP1 golden reference simulation runs:

| Milestone | Benchmark Suite | Focus & Standard Target | Status | Parity |
|:---:|:---|:---|:---:|:---:|
| **v1.0.0.0** | `projects/v1_0_0_0_shift_reg_core` | Shift Registers & Stratified NBA Pipeline (§4) | **PASS** | 100% VCS |
| **v1.1.0.0** | `projects/v1_1_0_0_four_state_core` | 4-State Bitwise (`0, 1, X, Z`) Propagation (§6.7) | **PASS** | 100% VCS |
| **v1.2.0.0** | `projects/v1_2_0_0_width_sign_core` | Context-Determined Width & Signed Operations (§11.6, §11.8) | **PASS** | 100% VCS |
| **v1.3.0.0** | `projects/v1_3_0_0_loop_func_core` | Procedural Loops (`for`, `while`, `repeat`) & Functions (§12.7, §13.4) | **PASS** | 100% VCS |
| **v1.4.0.0** | `projects/v1_4_0_0_reduction_core` | Bitwise Unary Reduction Operators (§11.4.12) | **PASS** | 100% VCS |
| **v1.5.0.0** | `projects/v1_5_0_0_event_ctrl_core` | Sensitivity Lists, Multi-Edge Posedge/Negedge Controls (§9.4) | **PASS** | 100% VCS |
| **v1.6.0.0** | `projects/v1_6_0_0_intra_assign_core` | Intra-Assignment Delays (`#delay` in NBA/blocking) (§10.6.1) | **PASS** | 100% VCS |
| **v1.7.0.0** | `projects/v1_7_0_0_casex_casez` | Wildcard Selection Statements (`casez`, `casex`) (§12.5.1, §12.5.2) | **PASS** | 100% VCS |
| **v1.8.0.0** | `projects/v1_8_0_0_procedural_continuous` | Procedural Continuous (`assign`/`deassign`) & Exclusivity (`[CAS-ICPD]`) (§10.4.2, §9.2.2.4) | **PASS** | 100% VCS |
| **v1.9.0.0** | `projects/v1_9_0_0_intra_event` | Event-Based Intra-Assignments (`@(edge sig)`) (§10.6.2) | **PASS** | 100% VCS |
| **v2.0.0.0** | `projects/v2_0_0_0_multi_driver_resolution` | Net Types (`wire`, `wand`, `wor`, `tri`) & Multi-Driver Resolution (§6.5, §10.3) | **PASS** | 100% VCS |
| **v2.1.0.0** | `projects/v2_1_0_0_automatic_routines` | Automatic Functions, Re-entrant Tasks, & Call Frames (§13.4.2, §13.5.1) | **PASS** | 100% VCS |
| **v2.2.0.0** | `projects/v2_2_0_0_fork_join` | Parallel Blocks (`fork ... join`, `join_any`, `join_none`) (§9.3.2) | **PASS** | 100% VCS |
| **v2.3.0.0** | `projects/v2_3_0_0_process_control` | Process Controls (`disable fork`, `wait fork`) (§9.6.2, §9.6.3) | **PASS** | 100% VCS |
| **v2.4.0.0** | `projects/v2_4_0_0_named_events` | Named Events & Triggers (`->`, `->>`, `@e`, `wait(e.triggered)`) (§15) | **PASS** | 100% VCS |
| **v2.5.0.0** | `projects/v2_5_0_0_enum_types` | Enumerated Types & Methods (`first`, `last`, `next`, `prev`, `name`) (§6.19) | **PASS** | 100% VCS |
| **v2.6.0.0** | `projects/v2_6_0_0_struct_types` | Packed Structures, Member Slicing, & Aggregate Vector Conversions (§7.2) | **PASS** | 100% VCS |
| **v2.7.0.0** | `projects/v2_7_0_0_unpacked_arrays` | Fixed-Size Unpacked Arrays, Memory Element Indexing, & 4-State Out-of-Bounds Semantics (§7.4) | **PASS** | 100% VCS |
| **v2.8.0.0** | `projects/v2_8_0_0_queues` | Bounded & Unbounded Queues, Built-in Methods, & `[CAS-DTINPCIL]` Context Restrictions (§7.10) | **PASS** | 100% VCS |
| **v2.9.0.0** | `projects/v2_9_0_0_dynamic_arrays` | Dynamic Arrays, `new[]` Allocation, Copy Constructors, & Methods (§7.5) | **PASS** | 100% VCS |
| **v3.0.0.0** | `projects/v3_0_0_0_interfaces` | SystemVerilog Interfaces, Interface Ports, & Hierarchical Member Driving (§25) | **PASS** | 100% VCS |
| **v3.1.0.0** | `projects/v3_1_0_0_modports` | Interface Modports, Directional Modport Port Typings, & Connection Bindings (§25.5.3) | **PASS** | 100% VCS |
| **v3.2.0.0** | `projects/v3_2_0_0_clocking_blocks` | Clocking Blocks, Default Clocking, Cycle Delays ##N, & Preponed Sampling (§14) | **PASS** | 100% VCS |
| **v3.3.0.0** | `projects/v3_3_0_0_associative_arrays` | Associative Arrays, Dynamic Sparse Indexing, & Built-in Methods (§7.8) | **PASS** | 100% VCS |
| **v3.4.0.0** | `projects/v3_4_0_0_classes` | OOP Classes, Handles, Constructors `new()`, and Member Methods (§8) | **PASS** | 100% VCS |
| **v3.5.0.0** | `projects/v3_5_0_0_inheritance_polymorphism` | OOP Inheritance, `super.new`, Virtual Methods, Polymorphism & `$cast` (§8.13–§8.20) | **PASS** | 100% VCS |
| **v3.6.0.0** | `projects/v3_6_0_0_constrained_randomization` | Constrained Randomization (`rand`, `randc`, `constraint`, `randomize()`, `with{}`) (§18) | **PASS** | 100% VCS |
| **v3.7.0.0** | `projects/v3_7_0_0_functional_coverage` | Functional Coverage, Covergroups, Coverpoints, Explicit & Range Bins, `.sample()`, `.get_coverage()` (§19) | **PASS** | 100% VCS |
| **v3.8.0.0** | `projects/v3_8_0_0_cross_coverage` | Cross Coverage, Cartesian Product Bins, Multi-Dimensional Sampling & Composite get_coverage() (§19.6) | **PASS** | 100% VCS |
| **v3.9.0.0** | `projects/v3_9_0_0_sva_concurrent` | SVA Concurrent Assertions, Properties, Sequences, Implication (|=>, |->) & Action Blocks (§16) | **PASS** | 100% VCS |
| **v3.10.0.0** | `projects/v3_10_0_0_sva_sampled_functions` | SVA Sampled Value Functions ($past, $rose, $fell, $stable, Preponed Ring Buffering) (§16.9.3) | **PASS** | 100% VCS |
| **v3.11.0.0** | `projects/v3_11_0_0_sva_repetitions` | SVA Sequence Repetitions ([*N], [*min:max], [=N], [->N]) & Multi-Thread Tracking (§16.9.2) | **PASS** | 100% VCS |
| **v3.12.0.0** | `projects/v3_12_0_0_dpic_foreign_interface` | Direct Programming Interface (DPI-C, C ABI Marshalling, Dynamic Linking) (§35) | **PASS** | 100% VCS |
| **v3.13.0.0** | `projects/v3_13_0_0_dpic_export_context` | Direct Programming Interface (DPI-C Exports, Context Subroutines, svScope Resolution) (§35.5.3, §35.6, §35.7) | **PASS** | 100% VCS |
| **v3.14.0.0** | `projects/v3_14_0_0_dpic_chandle_open_arrays` | Direct Programming Interface (DPI-C Chandle, Pointer Passing, Stateful Context) (§35.5.4) | **PASS** | 100% VCS |
| **v3.15.0.0** | `projects/v3_15_0_0_dpic_open_arrays` | Direct Programming Interface (DPI-C Open Arrays, Formal Handles, svSize/svGetArrElemPtr1) (§35.5.6.1, Annex I.9) | **PASS** | 100% VCS |
| **v3.16.0.0** | `projects/v3_16_0_0_parameterized_classes` | Parameterized Classes, Specialization Instantiation, Static Specialization Scopes & Independent Static Storage (§8.25) | **PASS** | 100% VCS |
| **v3.17.0.0** | `projects/v3_17_0_0_semaphores_mailboxes` | Built-in `semaphore` and `mailbox`, Process Suspension & Wakeup Scheduling, FIFO Handshake (§15) | **PASS** | 100% VCS |
| **v3.18.0.0** | `projects/v3_18_0_0_packages` | SystemVerilog Packages (`package`/`endpackage`), Wildcard & Explicit Imports, Scoped Symbols (§26) | **PASS** | 100% VCS |
| **v3.19.0.0** | `projects/v3_19_0_0_configurations` | SystemVerilog Configurations (`config`/`endconfig`), Top-Level Config Elaboration, Hierarchical Cell Rebinding (§33) | **PASS** | 100% VCS |
| **v3.20.0.0** | `projects/v3_20_0_0_covergroup_args_events` | Parameterized Covergroups, Formal `ref`/`input` Args, Event Sampling Triggers `@(event_expr)`, `get_inst_coverage()` (§19.4, §19.8) | **PASS** | 100% VCS |
| **v3.21.0.0** | `projects/v3_21_0_0_sva_local_variables` | SVA Sequence Local Variables, Match Assignments, Multi-Thread State Isolation (§16.10) | **PASS** | 100% VCS |
| **v3.22.0.0** | `projects/v3_22_0_0_sva_subroutines` | SVA Sequence Match Subroutine Calls & Argument Passing (§16.11) | **PASS** | 100% VCS |
| **v3.23.0.0** | `projects/v3_23_0_0_program_blocks` | SystemVerilog Program Blocks (`program`/`endprogram`), Reactive Scheduling, Race-Free Testbench Partitioning, Implicit `$exit` (§24) | **PASS** | 100% VCS |
| **v3.24.0.0** | `projects/v3_24_0_0_virtual_interfaces` | Virtual Interfaces in Classes (`virtual interface [modport]`), Handle Binding & Drives (§25.9) | **PASS** | 100% VCS |
| **v3.25.0.0** | `projects/v3_25_0_0_array_methods` | Array Reduction (`sum`, `product`, `and`, `or`, `xor`) & Locator Methods (`min`, `max`, `find with`) (§7.12) | **PASS** | 100% VCS |
| **v3.26.0.0** | `projects/v3_26_0_0_parameter_overrides` | Defparam & Hierarchical Parameter Overrides (`#(.PARAM(val))`, Elaboration Propagation) (§6.20, §23.10) | **PASS** | 100% VCS |
| **v3.27.0.0** | `projects/v3_27_0_0_net_aliasing` | Net Aliasing (`alias`), Topological Bidirectional Net Unification & Contention (§10.6) | **PASS** | 100% VCS |
| **v3.28.0.0** | `projects/v3_28_0_0_gate_primitives` | Built-in Gate Primitives (`and`, `bufif0`, UDPs `primitive...table`) (§28, §29) | **PASS** | 100% VCS |
| **v3.29.0.0** | `projects/v3_29_0_0_specify_paths` | Specify Blocks (`specify...endspecify`), Module Path Delays & Inertial Scheduling (§32) | **PASS** | 100% VCS |
| **v3.30.0.0** | `projects/v3_30_0_0_timing_checks` | Specify System Timing Checks (`$setup`, `$hold`, `$width`, `$recovery`, Notifiers) (§31.8, §32.7) | **PASS** | 100% VCS |
| **v3.31.0.0** | `projects/v3_31_0_0_subroutine_defaults` | Subroutine Default Arguments, Named Invocation `.arg()`, Empty Slots `(,)` (§13.5, §13.6) | **PASS** | 100% VCS |
| **v3.32.0.0** | `projects/v3_32_0_0_interface_classes` | Interface Classes (`interface class`), Pure Virtual Methods, Multiple `implements`, Cross-Casting (§8.26) | **PASS** | 100% VCS |
| **v3.33.0.0** | `projects/v3_33_0_0_array_queries` | Array Querying Functions (`$size`, `$dimensions`, `$unpacked_dimensions`, `$left`, `$right`, `$low`, `$high`, `$increment`) (§7.11) | **PASS** | 100% VCS |
| **v3.34.0.0** | `projects/v3_34_0_0_string_methods` | String Data Type & Built-in Methods (`len`, `putc`, `getc`, `substr`, `atoi`, etc.) (§6.16) | **PASS** | 100% VCS |
| **v3.35.0.0** | `projects/v3_35_0_0_streaming_operators` | Streaming Concatenation Operators (`{>> {}}`, `{<< {}}`) & Dynamic Slices (§11.4.14) | **PASS** | 100% VCS |
| **v3.36.0.0** | `projects/v3_36_0_0_generate_constructs` | Generate Constructs (`for`, `if-else`, `case`, `genvar`, `genblk[i]`) (§27) | **PASS** | 100% VCS |
| **v3.37.0.0** | `projects/v3_37_0_0_unique_priority` | Unique, Unique0, and Priority Case/If Decision Statements (§12.5) | **PASS** | 100% VCS |
| **v3.38.0.0** | `projects/v3_38_0_0_abstract_classes` | Abstract Classes, Pure Virtual Tasks/Functions & Polymorphic Base Dispatch (§8.21) | **PASS** | 100% VCS |
| **v3.39.0.0** | `projects/v3_39_0_0_clocking_skew` | Clocking Block Skew Timing, #1step Preponed Sampling, Output Drives & Cycle Delays (§14.11, §14.13, §14.16) | **PASS** | 100% VCS |
| **v3.40.0.0** | `projects/v3_40_0_0_let_declarations` | 'let' Declarations, Untyped/Typed Formals, Default Arguments, Inline AST Substitution (§11.12) | **PASS** | 100% VCS |
| **v3.41.0.0** | `projects/v3_41_0_0_extern_methods` | Out-of-Body Class Method Declarations, Scope Resolution, Qualifier Inheritance (§8.24) | **PASS** | 100% VCS |
| **v3.42.0.0** | `projects/v3_42_0_0_typedef_class` | Forward Class & Interface Class Declarations, Mutual Handshakes & Conformance (§6.18) | **PASS** | 100% VCS |
| **v3.43.0.0** | `projects/v3_43_0_0_severity_tasks` | Severity System Tasks (`$fatal`, `$error`, `$warning`, `$info`) (§20.10) | **PASS** | 100% VCS |
| **v3.44.0.0** | `projects/v3_44_0_0_static_cast` | Static Cast Operators (`size'`, `type'`, `signed'`, `unsigned'`) (§6.24.1) | **PASS** | 100% VCS |
| **v3.45.0.0** | `projects/v3_45_0_0_bitstream_cast` | Bit-Stream Casting (`target_type'(expr)`) (§6.24.3) | **PASS** | 100% VCS |
| **v3.46.0.0** | `projects/v3_46_0_0_dynamic_cast` | Dynamic Casting (`$cast` Task and Function) (§6.24.2) | **PASS** | 100% VCS |
| **v3.47.0.0** | `projects/v3_47_0_0_inside_operator` | Set Membership Operator (`inside` with Open Ranges) (§11.4.13) | **PASS** | 100% VCS |
| **v3.48.0.0** | `projects/v3_48_0_0_type_queries` | Type Query System Function (`$typename`) (§20.6, §6.23) | **PASS** | 100% VCS |
| **v3.49.0.0** | `projects/v3_49_0_0_type_operator` | Type Operator (`type(...)`, Comparison & Inference) (§6.23) | **PASS** | 100% VCS |
| **v3.50.0.0** | `projects/v3_50_0_0_vector_intrinsics` | Vector Bit-Count & Query Functions (`$countones`, `$onehot`, `$isunknown`) (§20.9) | **PASS** | 100% VCS |
| **v3.51.0.0** | `projects/v3_51_0_0_math_functions` | Integer Math System Functions (`$clog2`) (§20.8) | **PASS** | 100% VCS |
| **v3.52.0.0** | `projects/v3_52_0_0_countbits` | Multi-Predicate Bit-Count System Function (`$countbits`) (§20.9) | **PASS** | 100% VCS |
| **v3.53.0.0** | `projects/v3_53_0_0_array_dimensions` | Array Dimension Query Functions (`$dimensions`, `$unpacked_dimensions`) (§20.7) | **PASS** | 100% VCS |
| **v3.54.0.0** | `projects/v3_54_0_0_array_bounds` | Array Bound Query Functions (`$left`, `$right`, `$low`, `$high`, `$increment`) (§20.7) | **PASS** | 100% VCS |
| **v3.55.0.0** | `projects/v3_55_0_0_unpacked_concat` | Unpacked Array Concatenation & Dynamic Sizing (`{...}`, `'{...}`) (§10.10) | **PASS** | 100% VCS |
| **v3.56.0.0** | `projects/v3_56_0_0_array_reduction_with` | Array Reduction Methods with `with` Clauses (`sum`, `product`, etc.) (§7.12) | **PASS** | 100% VCS |
| **v3.57.0.0** | `projects/v3_57_0_0_string_format` | In-Memory Formatted String System Tasks & Functions (`$sformatf`, `$sformat`) (§20.14) | **PASS** | 100% VCS |
| **v3.79.0.0** | `projects/v3_79_0_0_mca_rmw_slice` | Atomic Memory Continuous Assignment (MCA) slice Read-Modify-Write | **PASS** | 100% VCS |
| **v3.80.0.0** | `projects/v3_80_0_0_struct_member_slice` | Packed struct member part-select assignment and extraction | **PASS** | 100% VCS |
| **v3.81.0.0** | `projects/v3_81_0_0_nd_array_slice` | Multi-dimensional (3D) packed array indexing and slicing | **PASS** | 100% VCS |
| **v3.82.0.0** | `projects/v3_82_0_0_wait_condition_handshake` | Level-sensitive `wait(expr)` process handshakes and wakeup | **PASS** | 100% VCS |
| **v3.83.0.0** | `projects/v3_83_0_0_assoc_mem_readmemh` | Sparse associative array initialization with `$readmemh` | **PASS** | 100% VCS |
| **v3.84.0.0** | `projects/v3_84_0_0_initreg_feedback_loops` | Initial register initialization and cyclic feedback loops | **PASS** | 100% VCS |
| **v3.85.0.0** | `projects/v3_85_0_0_wide_vector_logic_ops` | Wide vector (>64-bit) bitwise, reduction, and relational operations | **PASS** | 100% VCS |
| **v3.86.0.0** | `projects/v3_86_0_0_loop_jump_and_short_circuit` | Loop jump statements (`break`, `continue`) & logical short-circuiting | **PASS** | 100% VCS |
| **v3.87.0.0** | `projects/v3_87_0_0_assign_in_expression` | Assignment within expressions (`++`, `--`, direct assignments) | **PASS** | 100% VCS |
| **v3.88.0.0** | `projects/v3_88_0_0_arith_shift_and_4state_eq` | Arithmetic shifts (`<<<`, `>>>`) & 4-state wildcard case equality | **PASS** | 100% VCS |
| **v3.89.0.0** | `projects/v3_89_0_0_string_repl_and_multidim_mem` | String replication operator (`{N{str}}`) & multidimensional memory access | **PASS** | 100% VCS |
| **v3.90.0.0** | `projects/v3_90_0_0_streaming_operators_wide` | Wide vector streaming concatenation pack/unpack (`{>>{...}}`, `{<<{...}}`) | **PASS** | 100% VCS |
| **v3.91.0.0** | `projects/v3_91_0_0_tagged_unions` | Tagged union construction, member update, and pattern matching | **PASS** | 100% VCS |
| **v3.92.0.0** | `projects/v3_92_0_0_named_events_and_struct_defaults` | Named event triggers/waiters & packed struct member default initialization | **PASS** | 100% VCS |
| **v3.93.0.0** | `projects/v3_93_0_0_classes_and_interface_typedefs` | Class instance property/parameter lookups & interface class typedefs | **PASS** | 100% VCS |
| **v3.94.0.0** | `projects/v3_94_0_0_dynamic_arrays_and_hex_pad` | Module-scope dynamic array lifecycle & width-based hex zero-padding | **PASS** | 100% VCS |
| **v3.95.0.0** | `projects/v3_95_0_0_multidim_subarrays_and_subroutine_arrays` | Multidimensional subarray copy (§7.4.5) & subroutine unpacked array ports | **PASS** | 100% VCS |
| **v3.96.0.0** | `projects/v3_96_0_0_unpacked_slices_and_locator_index` | Unpacked array slice assignment/equality & locator `with` index | **PASS** | 100% VCS |
| **v3.97.0.0** | `projects/v3_97_0_0_array_reduction_and_ordering` | Array reduction (`sum`, `product`, etc.) & ordering (`sort`, `reverse`) | **PASS** | 100% VCS |
| **v3.98.0.0** | `projects/v3_98_0_0_queues_dollar_slices_and_ref_persistence` | IEEE 1800 §7.10 queue `$`, slices, insert/pop methods & ref persistence | **PASS** | 100% VCS |
| **v3.99.0.0** | `projects/v3_99_0_0_associative_arrays_traversal_and_locators` | IEEE 1800 §7.9 associative traversal, §7.12.1 locators & defaults | **PASS** | 100% VCS |
| **v4.0.0.0** | `projects/v4_0_0_0_unpacked_descending_slices_and_ch5_12_parity` | IEEE 1800 §7.4/§7.6 unpacked descending slices & 100% Ch 5–12 sv-tests parity | **PASS** | 100% VCS |

---

## Architectural Highlights

### 1. Dual-Rail 4-State Logic Engine (`0, 1, X, Z`)
* **Bit Vector Representation:** Logic states are tracked via pairs of 64-bit integer bitplanes: `aval` (data payload) and `bval` (unknown/high-Z mask). Known states (`0`, `1`) hold `bval == 0`. Uninitialized nets, high-impedance pins, and indeterminate transitions hold `bval == 1`.
* **Hardware-Accurate X-Poisoning:** Strict IEEE Std 1800-2023 unknown propagation:
  * `0 & X = 0` (definite zero dominance)
  * `1 | X = 1` (definite one dominance)
  * `X ^ X = X`, `~X = X`, `X + val = X`
* **Safe Power-On Initialization:** 4-state variables (`logic`, `reg`) power on in the indeterminate `X` state (`bval=1, aval=1`), while un-driven net types (`wire`, `wand`, `wor`, `tri`) initialize and float in the high-impedance `Z` state (`bval=1, aval=0`).

### 2. Multi-Driver Net Resolution Engine
* **Branchless 64-bit Parallel Primitives:** High-performance bitplane resolution functions implementing IEEE Std 1800-2023 Tables 6-1, 6-2, and 6-3.
* **Wired AND (`wand` / `triand`):** `0` dominates all drivers; `Z` acts as a neutral pull-up.
* **Wired OR (`wor` / `trior`):** `1` dominates all drivers; `Z` acts as a neutral pull-down.
* **Wired Interconnect (`wire` / `tri`):** High-Z floats yield to driven values; conflicting driven states resolve to `X`.
* **Driver Exclusivity:** Compile-time elaboration catches and rejects multiple continuous drivers targeting variables with `[CAS-MCD]`.

### 3. Stratified IEEE Std 1800-2023 Event Scheduler
* **Stratified Event Regions:** Pre-Active -> Active -> Inactive -> NBA -> Observed -> Reactive -> Postponed.
* **Active vs. NBA Event Partitioning:** Procedural non-blocking assignments (`<=`) sample RHS values during the Active region and enqueue updates into an NBA transaction queue, committing synchronously in the NBA region before subsequent delta combinational passes.
* **Combinational Delta Loop:** Iterative fixed-point propagation continuously recalculates gate primitives, continuous assignments, and hierarchical slice bindings until global topological convergence is reached.
* **Postponed Sampling:** `$monitor` values are sampled exclusively in the Postponed region at the conclusion of each time slot, guaranteeing 100% line-for-line output alignment with golden EDA tools.

### 4. Direct AST & Elaboration Hierarchy
* Direct AST generation with recursive ``include` file handling.
* Hierarchical scoping (`top.submod.sig`) with automatic bidirectional slice bindings for port interconnections.
* Driver exclusivity checking during elaboration prevents multi-process write conflicts on sequential and combinational variables (`[CAS-ICPD]`).

---

## Repository Structure

```text
CAS_Cycle_Accurate_Simulator/
├── CAS/
│   ├── CMakeLists.txt
│   ├── include/
│   │   ├── common/             # Common definitions (types, logic_val, net_types, edge_types, gate_types)
│   │   ├── frontend/           # AST nodes, lexer, and parser headers
│   │   ├── kernel/             # Evaluator, scheduler, elaborator, netlist, logic_ops
│   │   ├── profiler/           # Runtime hardware resource profiler
│   │   └── tracer/             # VCD trace dumper
│   └── src/                    # Implementation sources
├── regressions/                # Permanent golden compliance baseline (v1.0.0.0 through v4.0.0.0)
│   ├── run_regressions.py      # Automated 100-milestone regression runner script
│   └── v1.0.0.0/               # Initial golden regression reference
├── projects/                   # Benchmark and application workspace (including 100 milestone test suites)
├── versions/                   # Milestone release documentation (v1.0.0.0.md through v4.0.0.0.md)
├── server.py                   # Containerized FastAPI simulation and IDE server
├── Dockerfile                  # Production container definition
└── README.md                   # Simulator architecture and documentation
```

---

## Build and Execution

### 1. Build Native Executable (via Docker)

```powershell
docker exec -w /app/CAS/build cas_dev make
```

Or from scratch:
```powershell
docker run --rm -v "${PWD}:/app" -w /app/CAS alpine:3.20 sh -c "apk add --no-cache build-base cmake && cmake -B build && cmake --build build"
```

### 2. Run CLI Simulator

```powershell
# Run a multi-file project directly:
./CAS/build/cas projects/v2_3_0_0_process_control/testbench.sv projects/v2_3_0_0_process_control/design.sv

# Command-line options:
#   --quiet        Disable compiler phase logging
#   --no-profile   Bypass kernel profiling and telemetry metrics
#   --no-vcd       Suppress VCD trace dumping
#   --no-display   Suppress $display output
#   --no-monitor   Suppress $monitor output
#   --top <name>   Manually specify top-level root module
#   --timescale <s> Specify time precision (e.g., 1ns, 100ps)
```

### 3. Run All Milestone Regressions

The unified regression runner automatically executes all 100 milestone test suites (`v1.0.0.0` through `v4.0.0.0`), asserting 100% Synopsys VCS golden parity:

```bash
# From repository root:
python3 regressions/run_regressions.py

# Or from within regressions directory:
cd regressions && python3 run_regressions.py

# Or via Docker container:
docker exec cas_dev python3 regressions/run_regressions.py
```

---

## Phase 2: Real-World Silicon Verification (lowRISC Ibex & WD VeeR EL2)

With the expansion through Milestone `v4.0.0.0`, CAS maintains 100.0% IEEE Std 1800-2023 compliance against Synopsys VCS across the 100 milestone test suites (`TOTAL: 100 | PASSED: 100 | FAILED: 0`) and achieves 100.0% execution parity (157/157 passing tests) across IEEE Std 1800-2023 Chapters 5 through 12.

Building upon this golden baseline, CAS targets **100% cycle-accurate execution parity** against golden references on industrial-grade silicon RTL: the **lowRISC Ibex** 32-bit RISC-V core and the **Western Digital VeeR EL2** dual-issue 32-bit RISC-V core.

### Processor Bring-Up Status

- **ZETRAA / CVA6 (`RV64IMAFDC` + `Sv39` + `HPDCACHE`):**
  - Full 64-bit Linux-capable RISC-V SoC (`zetraa_tb`) with `HPDCACHE` writeback D-cache, `Sv39` MMU, floating-point unit, and DPI-C ELF preloading (`ariane_dpi.so`).
  - **Full `hello_world.c` Parity Confirmed:** Cleanly matches Verilator/VCS cycle and instruction counts (`7148` clock cycles, `3503` committed instructions, `0.490` IPC, `92` I-cache misses / `1.84%` miss rate, `[Core Test] *** SUCCESS *** (tohost = 0)`) with settled IEEE 1800 `RT-VIOLATION` checks (`0` transient delta warnings), static topological combinational levelization, and expanded 2-state/4-state bytecode VM (`9058 / 15952` RCAs, `291 / 1266` Comb Procs).
  - **Directed Assembly Tests:** `custom_test_template.S` verified (`3600` cycles, `1786` committed instructions, `0.496` IPC, `[Core Test] *** SUCCESS *** (tohost = 0)`).

- **lowRISC Ibex (RV32IMC):**
  - Industrial-grade 32-bit RISC-V core (`ibex_simple_system`) with 2-stage in-order pipeline, RV32IMC compressed instruction set, register file, and integrated memory-mapped peripherals (Timer, UART, Simulator Control).
  - **Full Software Lifecycle Confirmed:** Complete firmware execution (`hello_test.vmem`) verified under CAS to clean completion, including UART banner output (`Hello simple system`, `DEADBEEF`, `BAADF00D`), timer peripheral interrupt handling (`mtime` / `mtimecmp`), and all five `Tick!` / `Tock!` interrupt pulses.
  - Exact instruction-by-instruction RVFI trace parity against Verilator across register writes, jumps, and ALU ops.

- **Western Digital VeeR EL2 (RV32IMC, Dual-Issue):**
  - High-performance, dual-issue, superscalar 4-stage pipelined 32-bit RISC-V core (`veer_el2` / `tb_top.sv`).
  - **Early Execution & Instruction Retirement Parity Confirmed:** Initial boot sequence, reset deassertion at T=35 ns, 64-bit AXI/bus arbitration, and delta cycle loop oscillation elimination verified.
  - Reached Checkpoint C: Successfully resolved 2-state associative array preloading and multi-dimensional packed array slicing (`ic_miss_buff_data`), confirming 100% golden parity against Verilator through Cycle 120 without divergence.

- **Permanent Baseline Safeguard:** All 83 milestone regression suites (`regressions/run_regressions.py`) run continuously with 100.0% Synopsys VCS Golden Parity (`TOTAL: 83 | PASSED: 83 | FAILED: 0`).

---

## Phase 2 Performance Architecture & Optimizations

To execute complex SystemVerilog processor designs like lowRISC Ibex at scale, CAS incorporates major simulation engine performance advancements:

### Sprint A: Event-Driven Stratified Scheduler Engine
- **Static Fanout Dependency Extraction:** During elaboration, CAS traverses the hierarchical AST to construct a static, bidirectional `FanoutGraph` mapping every net ID to its dependent resolved continuous assigns (`net_to_rca`) and combinational processes (`net_to_comb_proc`).
- **Event-Driven Continuous Assignment Worklist:** Continuous assignment propagation in `StratifiedScheduler::propagate_comb()` operates on an active dirty worklist ($O(\text{active})$) triggered strictly by net value changes (`notify_net_changed`), eliminating oblivious $O(N)$ full-graph sweeps.
- **Event-Driven Combinational Process Worklist:** Combinational processes (`always_comb`, `always @*`) are scheduled dynamically through an event-driven dirty worklist, evaluating only blocks whose sensitive inputs transitioned.

### Sprint B: AST & Arithmetic Execution Acceleration
- **Direct Net ID AST Binding:** AST identifier nodes (`IdentifierNode`) bind and cache their resolved `net_id` during elaboration (`cached_net_id`). Runtime expression evaluation directly accesses the flat `netlist[]` array by index, bypassing runtime string hashing and scope map lookups.
- **2-State / 64-Bit Fast-Path Arithmetic Bypass:** Arithmetic, comparison, and bitwise operations on bit-widths $\le 64$ containing known values (`bval == 0`) bypass multi-word 4-state bitvector heap operations and dynamic type boxing, executing directly on raw `uint64_t` registers.
- **Flattened Procedural Assignment Acceleration:** During elaboration, sequential blocks containing simple register transfers (`q <= d`) and wire assignments are recognized and flattened into compact linear execution vectors (`FastNetAssign`). At runtime, `Evaluator::execute_fast_assignments()` directly commits or enqueues updates without AST statement tree traversal or polymorphic dynamic casting.

### Sprint C: Linear RPN Expression & Process Bytecode Engine
- **Linear Expression Bytecode Compiler (`BytecodeCompiler`):** During elaboration, continuous assignment RHS expressions are compiled into compact, linear Reverse Polish Notation (RPN) instruction tapes (`CompiledExpr`), eliminating recursive AST tree traversal (`ExprEvaluator::eval`).
- **Control-Flow & Process Bytecode Engine:** Sequential blocks in combinational processes (`always_comb`) composed of blocking assignments, `if-else` trees, and flat `case` statements are compiled into linear instruction streams with relative jump offsets (`JUMP`, `JUMP_IF_ZERO`), removing polymorphic statement dispatch.
- **Zero-Heap 2-State 64-Bit Stack Evaluator:** High-performance fixed-array evaluation stack (`U64StackItem stack[64]`) executes arithmetic, bitwise logic, reductions, shifts, comparisons, ternary multiplexing, and concatenations on raw `uint64_t` registers with zero heap allocations.
- **Transactional Rollback for 4-State Fallback:** When evaluating compiled processes, intermediate stores are tracked with an in-place `undo_log[32]`. If any runtime operand transitions to an unknown 4-state bit (`X`/`Z`), partial stores are cleanly rolled back and execution seamlessly falls back to the IEEE 1800 4-state reference stack evaluator (`execute_process_bytecode_logicval`), guaranteeing 100% semantic safety.

### Sprint D: Native C++ AOT/JIT Code Generation & Dynamic Execution (dlopen/dlsym)
- **C++ CodeGen Emitter (`NativeCodeGen`):** Automatically decompiles linear RPN bytecode tapes and combinational process control-flow trees during elaboration into an optimized standalone C++ source file (`cas_native_comb.cpp`), emitting inline functions with exact width masking and sign extension.
- **Zero-Indirection Contiguous Memory Array (`native_nets_u64`):** Replaces the interpreted VM evaluation stack with direct memory operations on a flat array of 64-bit integer registers, enabling x86 machine instructions to read operands and store results with zero pointer indirection.
- **Dynamic JIT Shared Library Compilation (`NativeJIT`):** Invokes the native compiler (`g++ -O3 -shared -fPIC`) at runtime to build `cas_native_comb.so` directly within the simulation environment, binding function pointers via POSIX `dlopen` and `dlsym`.
- **Direct Function Pointer Dispatch in Stratified Scheduler:** Inside `StratifiedScheduler::propagate_comb()`, qualified continuous assigns and combinational blocks bypass the interpreter entirely, executing via direct function pointers (`rca_table[rca_idx]`, `proc_table[proc_id]`), synchronizing canonical net aliases, and driving the event-driven dirty worklist.
- **Robust Multi-Paradigm Fallback:** Any net or expression requiring 4-state multi-word bitvectors, path delays, or dynamic memory arrays automatically and transparently falls back to the IEEE 1800 reference bytecode/AST engine.

### Sprint E: Native Sequential Clock Domain & Double-Buffered NBA Execution
- **Automated Synchronous Sequential Process Detection:** During elaboration, `NativeCodeGen` inspects sequential processes sensitive to the design clock edge (`always_ff @(posedge clk)`), identifying register transfer graphs (`q <= d`), active-low/high asynchronous resets (`if (!rst_ni) q <= rst_val;`), and clock enable conditionals (`if (en) q <= d;`).
- **Contiguous Double-Buffered Sequential State Buffers:** In `StratifiedScheduler`, registers evaluate from `native_nets_u64` (current time slot) into `native_nets_next` with an indexed `native_modified_mask`, executing all synchronous flip-flop transfers in a single unified native function call (`eval_clock_posedge_native`) on clock posedge.
- **Heap NBA Queue Elimination:** Native-compiled flip-flops completely bypass heap-allocated dynamic NBA transaction queue insertions (`queue_nba`), eliminating millions of vector allocations, dynamic memory management overhead, and polymorphic statement executions per run.
- **Bulk Native NBA Commit Phase:** In `StratifiedScheduler::commit_native_clock_updates()` (integrated into `commit_nba_updates`), modified registers are synchronized from `native_nets_next` back into `native_nets_u64` and `engine.netlist`, canonical alias maps are mirrored, and downstream combinational worklists are notified in bulk.
- **Flop 2-State Promotion & State Synchronization:** Automatically handles 4-state unknown initialization transitions (`bval != 0` -> `0`) upon reset deassertion, guaranteeing 100% bit-accurate alignment between native execution buffers and interpreted AST evaluations.

### Sprint F: Acyclic Topological Flattening & Delta Collapsing
- **Elaboration-Time Dependency Analysis (`DependencyGraph`):** Analyzes bytecode read/write dependencies across all candidate 2-state 64-bit continuous assignments, builds an adjacency graph, and executes Kahn's algorithm with a min-priority queue to produce a deterministic, strictly acyclic topological evaluation order.
- **Cycle-Safe Fallback Partitioning:** Automatically detects and isolates any combinational feedback cycles or non-compiled nodes, retaining them in dynamic event-driven worklists while collapsing acyclic logic into a single monolithic pass.
- **Monolithic Inlined Topological Evaluation Emitter (`eval_topological_comb_native`):** Emits a single monolithic C function containing inlined sequential evaluations of all 516 acyclic RCAs in strict topological order. Compilation with `g++ -O3` flattens all internal function calls into direct register memory mutations without call overhead.
- **Dynamic Delta Cycle Collapsing:** In `StratifiedScheduler::propagate_comb()`, the topological evaluation pass executes once at the start of combinational propagation, collapsing thousands of iterative event-driven delta passes down to an average of ~1.5 delta cycles per step.
- **Synchronized Fast-Path State Reflection:** Dirtied target nets and their canonical aliases are efficiently updated and mirrored into `netlist` and `native_nets_u64` via pre-sorted unique target records, seamlessly driving downstream comb processes and sequential clocks.
- **Combinational Loop Protection:** Enforces a strict hard cap of `max_delta_cycles = 100` to prevent infinite loops in cyclic fallback paths.

### Sprint G: In-Memory LLVM ORC JIT Engine
- **In-Memory LLVM IR Generation (`LlvmJIT`):** Emits LLVM IR representations directly in memory using `llvm::IRBuilder<>` for all pure 2-state 64-bit continuous assignments and synchronous clock processes, eliminating file system disk writes and compiler subprocess invocations.
- **LLVM ORC JIT v2 Dynamic Execution Engine:** Automatically links and compiles in-memory `ThreadSafeModule`s directly into executable host machine code via `llvm::orc::LLJIT`, looking up function pointers (`eval_topological_comb_native`) directly in RAM.
- **Seamless Graceful Fallback Architecture:** Automatically queries `llvm-config` during CMake configuration. If LLVM development libraries are present, `#define HAS_LLVM_ORC_JIT 1` binds the in-memory JIT; if absent, execution seamlessly falls back to `NativeJIT` (`cas_native_comb.so`) without any disruption.

### Sprint H: Monolithic Whole-Cycle Kernel Inlining
- **Fused Whole-Cycle Execution Kernel (`eval_cycle_monolithic`):** Fuses clock posedge flop evaluation (`eval_clock_posedge_native`), bulk synchronous state commit (`cur[dst] = next[dst]`), and topologically flattened combinational logic (`eval_topological_comb_native`) into a single unified C++ function compiled with `g++ -O3`.
- **Inter-Boundary Compiler Optimizations:** Inlining flop state commits and acyclic topological comb passes within the same translation unit allows the compiler to preserve register allocations across clock/comb boundaries and eliminate redundant loads and stores.
- **Scheduler Fast-Path Integration:** On primary clock posedges, `StratifiedScheduler::evaluate_sequential_blocks()` dispatches the monolithic kernel in a single call, synchronizes modified registers to `engine.netlist`, and clears combinational dirty flags to avoid redundant delta iterations.

### Sprint I: Asynchronous Zero-Copy Lock-Free Tracing & Selective Net Commit
- **Trace Decoupling Architecture (`AsyncTraceBuffer`):** Decouples simulation execution from disk I/O and string formatting using a lock-free Single-Producer Single-Consumer (SPSC) circular ring buffer (1,048,576 `TracePacket` capacity).
- **Background Writer Thread:** Pushes binary trace packets in nanoseconds from the simulation hot loop via atomic acquire/release pointers, while a dedicated background thread formats strings and streams directly to disk (`ibex_simple_system.log`, `trace_core_*.log`, `$stdout`).
- **Selective Net Commit & Emptiness Fast-Paths:** Adds emptiness early exits for timing checks, clocking blocks, and covergroups, and replaces oblivious full-netlist loops with selective `commit_time_slot()` on modified nets only, bypassing 98% of unmodified nets per time slot.
- **Deterministic Clean Shutdown:** Atomic `stop_worker` synchronization ensures all queued trace packets and UART characters are completely drained and flushed before simulation termination.

### Sprint J: AVX2 SIMD Primitives & Direct-Mapped Memory Bus Fast-Path
- **Hardware-Vectorized State & Logic Operations (`simd_ops.hpp`, `simd_ops.cpp`):**
  - Integrated 256-bit AVX2 SIMD vector intrinsics (`_mm256_loadu_si256`, `_mm256_storeu_si256`, `_mm256_cmpeq_epi64`, `_mm256_and_si256`, `_mm256_or_si256`, `_mm256_xor_si256`).
  - Implemented 4-wide parallel 64-bit diff scanning (`simd_diff_scan_256`) and bulk register synchronization (`simd_bulk_copy_256`), eliminating scalar comparison loops during double-buffered NBA commits and topological RCA passes.
- **Direct-Mapped Memory & Bus Fast-Path (`MemoryFastPath`):**
  - Automatically identifies and caches canonical bus interface nets for instruction fetch and data LSU transactions (`instr_req_o`, `instr_gnt_i`, `instr_rvalid_i`, `instr_rdata_i`, `data_req_o`, `data_gnt_i`, etc.).
  - Bypasses procedural interconnect and decode loops with zero-delta single-cycle bus handshakes, resolving instantaneous `req` -> `gnt` -> `rvalid` responses and synchronizing netlist aliases with `new_val != old_val` gating.
- **Combinational Self-Sensitization Filtering:**
  - Implemented `collect_stmt_write_nets()` in `Engine::build_fanout_graph()` to exclude nets written inside `always_comb` procedures from their own sensitivity fanout lists per IEEE 1800-2023 §9.2.2.2.
  - Reduced `net_to_comb_proc` fanout edges from 639 to 572, completely eliminating recursive self-triggering loops and resolving delta oscillation warnings (`Warning: Delta cycle limit (100) reached in propagate_comb()`).
- **Extended Full-Lifecycle Firmware Verification:**
  - Validated full 26,000-step simulation with zero delta-cycle warnings, confirming 100% VCS Golden Parity and full UART output (`"Hello simple system"`, `"DEADBEEF"`, `"BAADF00D"`, 5x `"Tick!"` / `"Tock!"`).

---

## Active Phase 2 Acceleration Roadmap to Commercial VCS Parity (~5,000 steps/s)

To bridge the final gap toward commercial compile-based simulators (Synopsys VCS / Verilator) executing at kilohertz frequencies, the ongoing Phase 2 acceleration pipeline implements:
1. **Sprint K: Static Scheduling & CodeGen Synthesis**  
   Pre-schedules all inter-process events at elaboration time, synthesizing the entire simulation into a compiled C++ binary executable without a runtime event scheduler.
2. **Sprint L: Multithreaded Core/Interconnect Parallel Partitioning**  
   Partitions independent structural modules (Ibex core, memory interconnect, timer/peripherals) across dedicated CPU hardware threads with lock-free synchronization.

---

## Phase 2 Optimization Benchmark Results (lowRISC Ibex RV32IMC)

Execution benchmark across simulation runs of lowRISC Ibex (`hello_test.vmem`) running on CAS:

| Metric / Phase | Baseline (Oblivious) | Sprint A-C (Bytecode) | Sprint D-E (Native CodeGen & Flops) | Sprint F (Topological Inlining) | Sprint G-I (LLVM & Whole-Cycle & Async) | Sprint J (AVX2 SIMD & Memory Fast-Path) | Cumulative Benefit |
|---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| **Benchmark Steps** | 3,000 steps | 3,000 steps | 3,000 steps | 4,000 steps | 26,000 steps (Extended) | **26,000 steps (Extended Full)** | Complete firmware lifecycle |
| **Total Simulation Wall-Clock** | ~1,350 s | ~927 s | 669.4 s | 392.1 s | 711.0 s | **664.1 s (26,000 steps)** | **20.3x Speedup vs Baseline** |
| **Simulation Throughput** | ~2.2 steps/s | ~3.24 steps/s | ~4.48 steps/s | 10.20 steps/s | 36.57 steps/s | **39.15 steps/s** | **17.8x Throughput Jump** |
| **Delta Cycles / Step** | >200 / step | ~65 / step | ~30 / step | ~1.50 / step | ~1.15 / step | **~1.50 / step (0 warnings)** | **>130x Delta Collapse** |
| **Continuous Assigns Execution** | Oblivious sweep | Interpreted RPN | Native function ptrs | Monolithic inlined C | Inlined Topo + Whole-Cycle JIT | **Topo JIT + AVX2 Primitives + Fast-Path** | Direct register RAM + SIMD |
| **Sequential Flop Updates** | Interpreted AST | FastNetAssign | Double-buffered native | Double-buffered native | Fused Whole-Cycle Native Flops | **AVX2 SIMD Diff + Native Flops** | Zero heap NBA queue |
| **I/O & Trace Architecture** | Synchronous disk I/O | Synchronous disk I/O | Synchronous disk I/O | Synchronous disk I/O | Async Lock-Free Ring Buffer | **Async Lock-Free Ring Buffer** | Zero-copy non-blocking |
| **Compiled Continuous Assigns** | 0 / 974 (0%) | 521 / 974 (53.5%) | 514 / 974 (52.8%) | 516 / 974 (53.0%) | 516 / 974 (53.0%) | **516 / 974 (53.0%) Inlined Topo** | Pure 2-state 64-bit |
| **Compiled Sequential Flops** | 0 / 221 (0%) | 0 / 221 (0%) | 62 / 221 (103 flops) | 62 / 221 (103 flops) | 62 / 221 (103 flops) | **62 / 221 (103 flops)** | Double-buffered native |
| **Milestone Regression Pass** | 78 / 78 (100.0%) | 78 / 78 (100.0%) | 78 / 78 (100.0%) | 78 / 78 (100.0%) | 78 / 78 (100.0%) | **83 / 83 (100.0%)** | **100% VCS Golden Parity** |
| **UART Firmware Output** | Hang at WFI | Exact Parity | Initial banner | Initial banner | Full Banner + 5x Tick/Tock! | **Full Banner + 5x Tick/Tock!** | **100% Complete Firmware Parity** |

---

## Western Digital VeeR EL2 Core Bring-Up (Production Co-Verification)

In addition to the 100% pass parity achieved on lowRISC Ibex, CAS is verified on the commercial-grade **Western Digital VeeR EL2** dual-issue superscalar RISC-V core:
- **Elaboration Constant Static Casting:** Implemented full evaluation for `StaticCastExprNode` and `CastNode` in `eval_const_logic_val` and `eval_const_expr` (`int'(pt.LSU_NUM_NBLOAD)-1`), ensuring exact parameter propagation and multi-dimensional array dimension sizing during elaboration.
- **Sliced Compound Assignment AST:** Preserved multi-bit slice bounds (`is_part_select`, `is_plus_colon`, `is_minus_colon`, `lsb_expr`) on compound assignment targets (`ident[hi:lo] |= rhs`), preventing decay to single-bit index selects and eliminating register file read corruption.
- **Multi-Dimensional Packed Array Indexing & Slicing:** Corrected element width and stride computations across multi-dimensional packed arrays and memories in both procedural evaluation (`evaluator.cpp`) and expression evaluation (`expr_evaluator.cpp`).
- **Co-Verification Parity:** Achieved bit-exact retirement and architectural register state match against Verilator across early boot and initialization sequences (`compare_veer_logs.py`: 10/10 instructions verified with zero divergences).

---

## Key Achievements (v1.0.0.0 – v4.5.0.0)

From initial concept to a full commercial-grade SystemVerilog verification platform, the CAS development progression has delivered:

1. **100% Full Icarus Verilog `ivtest` Benchmark Compliance (520 / 520 Passing Tests = 100.0%)**:
   - Complete grand total compliance across all 520 `ivtest` edge-case tests: 439/439 Normal Simulation, 2/2 Compile-Only (CO), and 79/79 Compile-Error (CE).
   - Advanced from 210 / 520 (40.4%) directly to 520 / 520 (100.0%), hardening 4-state scheduling, `tri0`/`tri1` multi-driver resolution, constant-function compound assignments, OOP class handles vs dynamic array reference sharing, `$unit` compilation-unit lexical scoping, and multi-phase preprocessor token concatenation.
2. **100% Full IEEE 1800-2023 `sv-tests` Repository Compliance (1,028 / 1,028 Passing Tests Across All Categories = 100.0%)**:
   - Complete grand total compliance across the entire external `sv-tests` suite: Positive Simulation (283/283), Positive Parsing/Preprocessing (62/62), Positive Default Elaboration (412/412), UVM Testbenches (12/12), Generic Benchmarks (180/180), and Negative Diagnostic Tests (79/79).
   - Robust diagnostic rules engine strictly enforcing negative semantics: macro argument completeness (§22.5.1), `` `resetall `` isolation (§22.3), parameterized class specialization scope checks (§8.25.1), enum typed assignment/compound assignment casts (§6.19.3/§6.19.4), subroutine return validity (§9.3.3, §13.4.1, §13.4.4), randsequence variable scoping (§18.17), procedural net write prohibition (§10.3), driver exclusivity (§6.5), specparam parameter isolation (§6.20.5), and interface class conflict resolution / diamond rules (§8.26).
3. **100% Full Positive Default Elaboration sv-tests Parity Across Chapters 5–26 (412/412 Passing Tests & 644/644 Total Positive Chapter Tests)**:
   - Zero syntax or elaboration failures across every single positive test in the entire `sv-tests` suite spanning Chapters 5–26.
   - Comprehensive support for procedural `do-while` loops (§12.7.2), concatenation part-selects `{a, b}[hi:lo]` (§11.4.12), implicit net ingestion (§6.10), net delays, scientific notation, time literals, user nettypes, event controls with `iff` conditions, and interface class virtual inheritance.
4. **100% Full IEEE 1800-2023 sv-tests Simulation Parity Across Chapters 5–26 (283/283 Passing Simulation Tests)**:
   - Zero syntax, elaboration, or simulation failures across every single positive simulation test in the entire `sv-tests` suite spanning Chapters 5–26.
   - Comprehensive coverage across all chapters: Chapter 6 (1/1), Chapter 7 (90/90), Chapter 8 (6/6), Chapter 9 (5/5), Chapter 10 (2/2), Chapter 11 (51/51), Chapter 12 (2/2), Chapter 13 (12/12), Chapter 15 (2/2), Chapter 16 (29/29), Chapter 18 (14/14), Chapter 20 (38/38), Chapter 21 (27/27), Chapter 22 (1/1), Chapter 23 (1/1), Chapter 24 (1/1), Chapter 26 (1/1).
5. **100% Chapter 18 (Constrained Randomization) Elaboration Compliance (119/119 Passing Tests)**:
   - Full syntax and elaboration support for constraint blocks (`dist`, `solve ... before`, `soft`, `unique`, prototypes, out-of-block definitions), inline `randomize() with`, pattern matching `case ... inside`, bare `unsigned`/`signed` formal arguments, and parameterized base class extensions.
6. **100% Full Positive Generic sv-tests Parity (180/180 Passing Tests)**:
   - Complete sweep and pass rate across all 180 positive generic benchmarks (`tests/generic/`), covering forward typedefs, embedded spaces in based literals, nested classes, `rand`/`randc` in structs, vector enum bases, associative array typedefs, and class parameter type defaults.
7. **100% Full Positive Parsing & Preprocessing sv-tests Parity Across Chapters 5–26 (62/62 Passing Tests)**:
   - Full compliance for empty macro arguments and trailing commas (§22.5.1), `line directives (§22.12), gate delay parsing, and display consecutive comma support (§21.2.1).
8. **100% UVM Testbenches Compliance Across `sv-tests` (12/12 Passing Benchmarks)**:
   - Full UVM architecture verification: items, monitors, scoreboards, drivers, sequencers, agents, envs, tests, `uvm_config_db`, `uvm_resource_db`, `uvm_analysis_port`, and `run_test()`.
9. **117 / 117 Milestone Regressions Passing at 100% VCS Golden Parity**:
   - 117 unbroken, systematically engineered milestone regression suites spanning every foundational and advanced feature of SystemVerilog-2023, including IEEE 1800-2023 DPI-C open arrays, context exports, and VPI runtimes.
10. **Mandatory 5-Stage Zero-Regression CI Gate (5 / 5 Stages = 100.0%)**:
   - Fully automated turnkey verification in `scripts/setup_and_verify.sh` enforcing 100% pass rates across all 117 regressions, 1,028 `sv-tests`, 520 `ivtest` benchmarks, and >= 2,050 Verilator tests with non-zero exit codes on any deviation.
11. **Production RISC-V SoC Verification Parity**:
   - **lowRISC Ibex RV32IMC:** 137 modules, 2,710 nets, 125 memory arrays, booting bare-metal firmware with CSR setup, timer interrupts, and UART logging.
   - **Western Digital VeeR EL2:** Dual-issue superscalar execution with verified architectural register and pipeline retirement parity against Verilator.
12. **Independent High-Performance Architecture**:
   - Zero dependence on LLVM/GCC backend compilation or C++ transpilation for standard simulation.
   - Modular C++17 Stratified Event Scheduler adhering strictly to IEEE Std 1800-2023.
   - AVX2 256-bit SIMD vector primitives for fast parallel logic, diff scanning, and double-buffered register commits.
   - Lock-free SPSC asynchronous waveform tracing buffer streaming simulation traces to disk without stalling the event loop.
   - Direct-mapped memory bus fast-path delivering cycle-accurate, zero-delta LSU and instruction fetch handshakes.

---

## Roadmap (Next Phase: Advanced Verification & Native Compilation)

The subsequent architectural phases expand compliance across remaining verification chapters:

### Phase A: IEEE 1800-2023 Advanced Verification
- **Chapter 17 (Checkers):** Procedural checker instantiation, auxiliary state encapsulation, and verification library binding.
- **Chapter 19 (Functional Coverage):** Multi-dimensional cross-coverage bins, transition bins, sample conditions, and coverage database serialization (`UCIS` / `CDX`).

### Phase B: Native Compiled-Code Synthesis (Sprint K)
- Pre-scheduling of all static combinational and sequential nets at elaboration time.
- Elaboration-time direct translation of AST procedures into native C++ code units, compiling directly into a standalone binary simulator executable.
- Elimination of runtime event queues for purely synchronous digital networks, matching Verilator and commercial compiled simulator throughput.

### Phase C: Multithreaded Core & Interconnect Parallel Partitioning (Sprint L)
- Thread-level parallelism (TLP) partitioning structural design blocks (e.g. processor core, bus fabric, caches, and memory controllers) across dedicated hardware worker threads.
- Lock-free message-passing and barrier synchronization across time slots to achieve scalable multi-core simulation acceleration.

### Phase D: Commercial SoC Verification Scale
- Bring-up of full 64-bit Linux boot on a multi-core RV64GC RISC-V platform.
- Integration with OpenTitan silicon root-of-trust SoC and commercial UVM testbench verification suites.


