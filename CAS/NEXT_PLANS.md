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
- [ ] **Static Topological Sorting of Combinational Cones:** Topologically sort loop-free continuous assignments and combinational blocks at elaboration time so each clock edge evaluates in a single pass instead of ~98k delta-cycle iterations.
- [ ] **Expand Bytecode Compilation Coverage:** Compile the remaining continuous assignments (currently 16.7%) and `always_comb` blocks (currently 1.9%) into fast bytecode opcodes.
- [ ] **IEEE 1800 Settled `RT-VIOLATION` Checks:** Defer `unique`/`priority` `if`/`case` violation checks to the end of the Active/Reactive region after combinational signals settle.
- [ ] **Directed RISC-V ISA Tests (`riscv-tests`):** Run directed RV64I, M, A (atomics), F/D (floating-point), traps/exceptions, and `Sv39` virtual memory tests on ZETRAA via `./zetraa_run.sh cas`.

---

## Phase 4: Repository Cleanup & Version Release
**Goal:** Leave the repository spotless, update documentation, and tag/record the new release.
- [ ] **Repository Cleanup:** Remove stale temporary scripts, stray logs, build artifacts, and untracked scratch files across `/app/CAS`; verify `.gitignore` covers `casdb-work/`, `build/`, and temporary test outputs.
- [ ] **Documentation & Version Release:**
  - Update `README.md` with current capabilities, CLI flags (`--work-dir`, `--studio`, `--debug`, `--profile`, `--vcd`), and verified RISC-V core results (Ibex & ZETRAA).
  - Add a new release notes file in the `version/` folder summarizing the milestone fixes and benchmarks.
  - Commit and push the clean release to `origin/main`.

---

## Phase 5: Full End-to-End Verification Gate (Must Pass 100% Before Refactoring)
**Goal:** Confirm zero regressions across every test suite and target design before touching code structure.
1. [ ] **All Unit & Kernel Regressions:** Run the complete CAS regression suite (`ctest` / master kernel regressions) — 100% pass.
2. [ ] **All Benchmarks:** Run the full CAS benchmark suite and record updated wall-clock/cycle telemetry.
3. [ ] **Ibex RISC-V Core:** Run full Ibex verification and confirm zero regressions.
4. [ ] **ZETRAA RISC-V Core:** Run full ZETRAA `hello_world.c` (`7148` cycles, `3503` instructions, `0.490` IPC, `[Core Test] *** SUCCESS *** (tohost = 0)`) and directed ISA tests.

---

## Phase 6: Codebase Modularization & Refactoring
**Goal:** Begin only after Phase 5 passes 100%.
- [ ] Decompose monolithic translation units (`elaborator.cpp`, `evaluator.cpp`, `expr_evaluator.cpp`, `parser_module.cpp`) into focused, cohesive 500–800 line modules with clean headers.
- [ ] Re-verify the Phase 5 regression gate after each refactoring milestone.
