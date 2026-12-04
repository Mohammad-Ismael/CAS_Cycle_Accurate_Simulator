# CAS (Cycle-Accurate Simulator) CLI & Environment Flag Reference

This document lists all supported CLI flags (from `CAS/src/main.cpp`) and environment variables (`CAS_*` across `CAS/src/`) for the `cas` simulator binary.

---

## 1. Execution Tier & JIT Compilation

| Flag / Variable | Syntax / Default | What It Does | When to Use | Startup / Runtime Overhead |
|---|---|---|---|---|
| `--fast` | Flag (default) | Enables Bytecode VM + Native C++ JIT (`-O2`, cached by RTL + `cas` binary hash in `/tmp/cas_native_cache`). | Production / multi-thousand-cycle runs (ZETRAA, Ibex, long regressions). | ~10–30s cold JIT compile (0s on cache hit); fastest runtime. |
| `--quick` / `--no-jit` | Flag (off) | Sets `CAS_NO_NATIVE=1`: runs Bytecode VM + AST fallback without Native C++ JIT compilation. | Rapid RTL edit-compile-test loops with short simulations. | ~1–2s startup; slower steady-state than `--fast`. |
| `--debug` / `--interp` | Flag (off) | Sets `CAS_NO_NATIVE=1` and `CAS_NO_BYTECODE=1` (`--debug` also enables debug logging): runs pure AST interpreter. | Single-step debugging, elaborator/evaluator triage, or short unit tests. | ~1s startup; slowest runtime. |
| `--jit-opt=O0` / `--jit-opt=O2` | Flag (`O2` default) | Sets `CAS_JIT_OPT=O0` or `O2` to control `g++` optimization level for JIT shards. | Use `--jit-opt=O0` for faster cold JIT compilation on medium runs; `O2` for max throughput. | `-O0` cuts cold JIT compile time; `-O2` maximizes runtime speed. |
| `--native-codegen` | Flag (auto for >=100 nets) | Forces Native C++ JIT codegen even on small designs (<100 nets). | Benchmarking Native JIT on small testbenches. | Adds ~1–2s `g++` compile on small designs. |
| `CAS_NO_NATIVE` | Env (`unset`) | Disables Native C++ JIT compilation (`1` = disabled). | Equivalent to `--quick` / `--no-jit` when invoked via wrapper scripts. | ~1–2s startup; bytecode + AST runtime. |
| `CAS_NO_BYTECODE` | Env (`unset`) | Disables Bytecode VM compilation (`1` = disabled). | Isolating pure AST evaluation from bytecode VM. | Zero bytecode compile overhead; AST runtime. |
| `CAS_JIT_OPT` | Env (`O2`) | Selects `g++` optimization level (`O0` or `O2`) for Native JIT shards. | Env-var equivalent of `--jit-opt=O0\|O2`. | `-O0` faster compile; `-O2` faster execution. |
| `CAS_NATIVE_CACHE_DIR` | Env (`/tmp/cas_native_cache`) | Overrides directory used for cached JIT `.so` libraries and shard build dirs. | CI sandboxes or custom persistent cache locations. | Negligible. |
| `CAS_NATIVE_CODEGEN` | Env (`unset`) | Forces Native C++ JIT codegen regardless of netlist size. | Env-var equivalent of `--native-codegen`. | Adds JIT compile on small designs. |
| `CAS_NATIVE_CODEGEN_PATH` | Env (`unset`) | Overrides output path for generated C++ source (default `/tmp/cas_native_comb.cpp`). | Inspecting generated C++ kernel source for a specific run. | Negligible. |
| `CAS_NATIVE_SO_PATH` | Env (`unset`) | Overrides output path for compiled shared library. | Custom `.so` placement or inspection. | Negligible. |
| `CAS_NO_TOPO` | Env (`unset`) | Disables `eval_topological_comb_native` acyclic RCA fast path. | Debugging topological vs. event-driven RCA ordering. | Increases `propagate_comb` delta-queue overhead. |
| `CAS_NO_SEQ_PROC` | Env (`unset`) | Disables native C++ sequential process lowering in `codegen.cpp`. | Isolating sequential process codegen bugs. | Falls back to bytecode/AST sequential evaluation. |
| `CAS_ENABLE_TOPO` | Env (`unset`) | Enables LLVM JIT topological fallback when Native C++ JIT is inactive. | Testing LLVM JIT path. | LLVM JIT compile overhead. |

---

## 2. Debugging & Waveforms

| Flag / Variable | Syntax / Default | What It Does | When to Use | Startup / Runtime Overhead |
|---|---|---|---|---|
| `--vcd` / `--no-vcd` | Flag (`--no-vcd` default) | Enables or disables VCD waveform dumping. | Waveform inspection in GTKWave / Surfer. | Moderate–high I/O overhead on large designs. |
| `--no-debug` | Flag (default) | Disables `--debug` verbose debug mode. | Explicitly overriding earlier `--debug` flags. | None. |
| `--studio` | Flag (off) | Enables CAS Studio mode / integration. | Interactive studio sessions. | Minimal. |
| `--quiet` | Flag (off) | Reduces console verbosity (`verbose = false`). | Clean CI logs or regression runners. | Slightly less stdout I/O. |
| `--no-display` | Flag (off) | Suppresses `$display` / `$write` output. | Benchmarking pure RTL throughput without console I/O. | Reduces stdout overhead. |
| `--no-monitor` | Flag (off) | Suppresses `$monitor` output. | Suppressing noisy monitor prints. | Reduces stdout overhead. |
| `--no-finish-msg` | Flag (off) | Suppresses `[CAS $finish ...]` termination banner. | Exact stdout parity diffs against golden logs. | None. |

---

## 3. Simulation Control & Timing

| Flag / Variable | Syntax / Default | What It Does | When to Use | Startup / Runtime Overhead |
|---|---|---|---|---|
| `--max-cycles <N>` | Flag (unlimited) | Stops simulation after `<N>` clock cycles / scheduler steps. | Bounded verification runs (e.g., `--max-cycles 6000`). | None. |
| `--top <mod>` / `-top <mod>` | Flag (auto-detect) | Explicitly specifies the top-level module to elaborate. | Multi-top filelists or testbenches with uninstantiated modules. | None. |
| `--work-dir <dir>` / `-Mdir <dir>` | Flag (`.`) | Sets working directory for CAS database / artifacts (`--work-dir=<dir>`, `-Mdir=<dir>` also supported). | Separating build/sim artifacts per test run. | None. |
| `-f <file>` / `-F <file>` | Flag | Reads CLI arguments and source files from a command filelist. | Large SoC designs (ZETRAA, Ibex). | None. |
| `-I <dir>` / `+incdir+<dir>` | Flag | Adds an include directory for `` `include `` resolution. | Designs with header search paths. | None. |
| `-D <macro>` / `+define+<macro>` | Flag | Defines a preprocessor macro (`NAME` or `NAME=VAL`). | Conditional compilation (`SYNTHESIS`, `VERILATOR`, etc.). | None. |
| `-u` | Flag (off) | Uppercases identifiers (legacy Verilog compatibility). | Legacy case-insensitive Verilog testbenches. | None. |
| `-P <p>=<v>` / `-G <p>=<v>` / `-p <p>=<v>` / `-g<p>=<v>` | Flag | Overrides top-level module parameter values. | Parameterized testbench configurations. | None. |
| `+firmware=<path>` | Plusarg | Sets top-level `SRAMInitFile` parameter to `<path>`. | Loading `.vmem` firmware into Ibex/SoC SRAM. | None. |
| `+<plusarg>` | Plusarg | Passes runtime plusargs for `$test$plusargs` / `$value$plusargs`. | Passing `+PRELOAD=...`, `+elf_file=...`, etc. | None. |
| `--timescale <ts>` | Flag | Sets default timescale (e.g., `1ns/1ps`). | Designs missing `` `timescale `` directives. | None. |
| `--initreg <mode>` / `+initreg+<mode>` | Flag | Sets initial register randomization/initialization mode (`0`, `1`, `x`, `random`). | X-propagation or reset-independent initialization testing. | Negligible. |
| `-sv_lib <path>` / `--sv_lib <path>` | Flag | Loads a compiled DPI-C shared library (`-sv_lib=<path>` also supported). | Designs using DPI-C imports (`ariane_dpi.so`). | Shared library load at startup. |
| `-vpi <path>` / `--vpi <path>` / `-loadvpi <path>` | Flag | Loads a VPI shared library plugin (`=<path>` variants also supported). | VPI-based testbenches or cosimulation. | Shared library load at startup. |
| `--parse-only` | Flag (off) | Parses and preprocesses input files, then exits. | Fast syntax-check / lint gates. | Minimal (skips elaboration & sim). |
| `--elab-only` | Flag (off) | Parses and elaborates design, then exits without simulating. | Checking elaboration / parameter resolution. | Skips JIT & simulation. |
| `-S` | Flag | Rejected with error (synthesis mode not supported). | N/A | N/A |

---

## 4. Profiling & Diagnostics

| Flag / Variable | Syntax / Default | What It Does | When to Use | Startup / Runtime Overhead |
|---|---|---|---|---|
| `--profile` | Flag (off) | Enables engine-level profiling counters. | General simulation profiling. | Low. |
| `--no-profile` | Flag (default) | Disables `--profile`. | Default runs. | None. |
| `CAS_NATIVE_PROFILE` | Env (`unset`) | Prints `[CAS_NATIVE_PROFILE]` breakdown (`sim_total_ms`, `comb_topo_ms`, `rca_*_ms`, `proc_*_ms`, `seq_*_ms`). | Identifying simulator hotspots across native/bytecode/AST tiers. | Minimal (~<1% timing overhead). |
| `CAS_AUDIT_HOT_PROCS` | Env (`unset`) | Prints `[HOT_PROC_AST_TOP15]` (requires `CAS_NATIVE_PROFILE=1`): top 15 uncompiled `always_comb` AST processes by ms. | Finding remaining `proc_ast_ms` bottlenecks. | Low (only tracks AST-fallback comb procs). |
| `CAS_AUDIT_RT_CALLS` | Env (`unset`) | Prints `[CAS_AUDIT_RT_CALLS]` (`1` = enabled): dynamic call counts for `LEAF_U64` and `EXEC_STMT` callbacks inside AST-Native code. | Pinpointing remaining `_cas_rt` callbacks in `ast_codegen.cpp`. | Moderate when enabled (hash-map increment per callback). |
| `CAS_AUDIT_AST_CODEGEN` | Env (`unset`) | Prints AST-Native codegen coverage summary during C++ emission. | Auditing how many RCAs/procs `AstNativeCodeGen` lowered. | None at runtime. |
| `CAS_AUDIT_REMAINING` | Env (`unset`) | Prints remaining uncompiled processes/RCAs after bytecode compilation. | Auditing `BytecodeCompiler` coverage. | None at runtime. |
| `CAS_BYTECODE_STATS` | Env (`unset`) | Prints `[CAS_BYTECODE_STATS]` compilation counts for sequential & combinational processes. | Checking bytecode compiler hit rates. | None at runtime. |
