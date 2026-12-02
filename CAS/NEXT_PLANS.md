# CAS Simulator — Next Development & Release Roadmap

**Current Verified Baseline**
- **CAS (`main`)**: `1b8f6d9` (`casdb-work/` architecture, unbased `'1` port expansion, `parameter type` procedural variable widths, clean Verilator/VCS-compatible `stdout`)
- **ZETRAA (`main`)**: `9f2a9af1` (`hello_world.c` verified end-to-end: `7148` cycles, `3503` retired instructions, `0.490` IPC, `92` I-cache misses / `1.84%` miss rate, `[Core Test] *** SUCCESS *** (tohost = 0)`)

---

## Phase 1: ZETRAA Testbench Coexistence Guard (`ifdef CAS`)
**Goal:** Allow VCS (`141470 ns` / `7066` cycles) and CAS (`7160 ns` / `7148` cycles) to coexist in `/app/projects/ZETRAA` with zero interference.
- [x] Wrap the `1ns` `CLOCK_PERIOD`, `repeat(20)` reset, and `4ns` `RTC_CLOCK_PERIOD` overrides in `corev_apu/tb/zetraa_tb.sv` inside `` `ifdef CAS `` / `` `else `` (preserving the original `20ns` / `repeat(200)` VCS defaults in the `` `else `` branch).
- [x] Add `+define+CAS=1` to `/app/scripts/zetraa_cas_files.f`.
- [x] Verify `--max-cycles 20` on ZETRAA and commit to `/app/projects/ZETRAA`.

---

## Phase 2: Reconnect CAS Studio (`--studio` + `casdb-work/`)
**Goal:** Restore all four CAS Studio GUI features while keeping default CLI `cas` output (`stdout`) and `zetraa_run.sh` 100% Verilator/VCS-identical.
- [x] **Clickable `$display` Source Links:** Emit structured `<file>:<line>` metadata into `<work-dir>/display_locations.jsonl` (and inline when `--studio` is passed) so clicking any `$display` line in CAS Studio jumps directly to the SystemVerilog source line.
- [x] **Profiler View:** Connect CAS Studio to `<work-dir>/telemetry.json` and pass `--profile` in Studio runs.
- [x] **Topology View:** Export elaborated module/port/net hierarchy (`<work-dir>/topology.json`) and wire it into CAS Studio's Topology panel.
- [x] **Compiler Debug View:** Connect CAS Studio to `<work-dir>/compile.log` (and `--debug` when launched from Studio).
- [x] Verify standalone Studio run (`/tmp/test_casdb.sv` with `--studio --debug --profile`) and ZETRAA `--max-cycles 20` parity.

---

## Phase 3: Runtime Speed Optimization & Directed RISC-V ISA Tests
**Goal:** Cut ZETRAA `hello_world.c` simulation wall-clock time from ~38 minutes down to ~1–2 minutes and expand ISA verification coverage.
- [x] **Static Topological Sorting of Combinational Cones:** Topologically sort continuous assignments and combinational blocks (`compute_comb_levels()` + level-sorted `dirty_rcas`/`dirty_comb_procs` in `scheduler.cpp`) — cut ZETRAA `hello_world.c` wall-clock from ~38 min to ~17.8 min (`1068s`, 2.2x speedup; delta cycles cut from ~98k to `35778`).
- [x] **Expand Bytecode Compilation Coverage:** Compile `IndexSelectNode`, `MemberAccessNode` (bound nets & packed struct slices), `ReplicateNode`, `StaticCastExprNode`/`CastNode`, `BlockingAssignNode` slices (`STORE_NET_SLICE`), and `casez`/`casex` (`CASEZ_EQ`/`CASEX_EQ`), raising ZETRAA bytecode coverage from `2610/15952` RCAs (`16.3%`) and `24/1266` Comb Procs (`1.9%`) to `9058/15952` (`56.8%`) and `291/1266` (`23.0%`).
- [x] **IEEE 1800 Settled `RT-VIOLATION` Checks:** Defer `unique`/`priority` `if`/`case` violation checks to the end of `propagate_comb()` after combinational signals settle (`0` transient `RT-VIOLATION`s on ZETRAA).
- [x] **Directed RISC-V Tests on ZETRAA:** Verified `hello_world.c` (`7148` cycles, `3503` instrs, `0.490` IPC, `*** SUCCESS *** (tohost = 0)`) and `custom_test_template.S` (`3600` cycles, `1786` instrs, `0.496` IPC, `*** SUCCESS *** (tohost = 0)`); `csr_test.S` ran to completion (`3702` cycles, `1818` instrs, `tohost = 1337`). (`riscv-tests/` submodule not present in ZETRAA.)

---

## Phase 4: Repository Cleanup & Version Release
**Goal:** Leave the repository spotless, update documentation, and tag/record the new release.
- [x] **Repository Cleanup:** Removed `casdb-work/` and stray `.dasm`/`.traces` artifacts; updated `.gitignore` for `casdb-work/`, `**/casdb-work/`, `*.dasm`, and `*.traces`.
- [x] **Documentation & Version Release:**
  - Updated `README.md` with `--work-dir`/`-Mdir`, `--studio`, `--debug`, `--profile`, `-f`, `-sv_lib`, `casdb-work/` layout, and ZETRAA `RV64IMAFDC` + `Sv39` + `HPDCACHE` parity results.
  - Added `versions/v4.9.0.0.md` and bumped `VERSION` to `v4.9.0.0`.
  - Committed and pushed the clean release (`v4.9.0.0`) to `origin/main`.

---

## Phase 5: Full End-to-End Verification Gate (Must Pass 100% Before Refactoring)
**Goal:** Confirm zero regressions across every test suite and target design before touching code structure.
1. [x] **All Unit & Kernel Regressions:** Ran `python3 /app/regression_testing/run_regressions.py` — `117 / 117` passed (`0` failed, commits `7111d63..fd6954b`).
2. [x] **All Benchmarks:** Ran `python3 /app/benchmarks/run_sv_tests.py` (`1028 / 1028` passed, `100.0%`) and `python3 /app/benchmarks/run_ivtest.py` (`520 / 520` passed, `100.0%`).
3. [x] **Ibex RISC-V Core:** Ran `/app/scripts/run_ibex_demo.sh` (`Hello simple system`, `DEADBEEF`, `BAADF00D`, `0` `'x'`/`'z'` writebacks) and `python3 /app/scripts/verify_ibex_spike.py` (`178 / 178` instructions verified, `0` mismatches, `100.0%` Spike lockstep parity).
4. [x] **ZETRAA RISC-V Core:** Ran `./zetraa_run.sh cas hello_world.c --max-cycles 20000` (`7148` cycles, `3503` committed instructions, `0.490` IPC, `92` I-cache misses / `1.84%` miss rate, `[Core Test] *** SUCCESS *** (tohost = 0)`).

---

## Phase 6: Codebase Modularization & Refactoring
**Goal:** Begin only after Phase 5 passes 100%.
- [x] Decompose monolithic translation units (`parser_module.cpp`, `expr_evaluator.cpp`, `elaborator.cpp`, `evaluator.cpp`, `scheduler.cpp`, `parser_expr.cpp`, `parser_stmt.cpp`, `engine.cpp`, `lexer.cpp`) into focused, cohesive units across Stages 6.1–6.6.
- [x] Re-verify the Phase 5 regression gate after each refactoring milestone (`117/117` regressions, `1028/1028` `sv-tests`, `520/520` `ivtest`, `178/178` Ibex Spike lockstep parity, and ZETRAA `hello_world.c` `7148` cycles / `3503` committed instrs / `0.490` IPC / `[Core Test] *** SUCCESS *** (tohost = 0)`).
