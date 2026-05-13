# Agent Instructions

Operating rules for AI coding assistants (Cursor, GitHub Copilot, Claude Code, etc.) working in this repository. For repository layout, build commands, scripts, formatting, and coding style, see [`CONVENTIONS.md`](./CONVENTIONS.md).

## Behavioral rules (agent-specific, do not skip)

1. **Don't commit unless explicitly asked.**
2. **Don't install tools, switch compilers, or change build configurations without confirmation.** If `clang-format`, `cmake`, `hipcc`, `ctest`, `lcov`, etc. is missing, stop and ask the user.
3. **Use existing scripts for common tasks** — check [`scripts/README.md`](./scripts/README.md) before writing one-off shell or Python (benchmarking, profiling, test-data generation, coverage, etc.). Extend an existing script rather than working around it. New common tasks should become new scripts, not chat-only commands.
4. **Don't refactor opportunistically.** Stay focused on the requested change. Don't reformat, rename, or restructure unrelated code in the same diff.
5. **Don't reformat untracked or vendored code.** Only run `clang-format` on tracked first-party files (covered by the batch command in [`CONVENTIONS.md`](./CONVENTIONS.md#code-formatting)).

## Key pitfalls

- **`.cu` files are HIP/ROCm, not CUDA.** GPU code under `minimap2/chain/src/gpu/` and `minimap2/align/src/gpu/` uses HIP compiled via `hipcc`. Don't add CUDA-only APIs or headers.
- **`external/` contains git submodules** (simde, googletest, cJSON, spdlog, ittapi). Never modify files in `external/`.
- **Test data is generated, not hand-written.** Use `scripts/generate_test_data.py` to produce JSON test data from actual minimap2 runs. See [`tests/README.md`](./tests/README.md).
- **Build output goes under `out/<preset>/build/`**, not `build/`. The `build/` directory in the repo root may be stale.

## Architecture awareness

The mapping pipeline has three stages — **seed → chain → align** — each in its own module under `minimap2/`. GPU acceleration is available for chain and align independently. The library dependency chain is: `core → seed → chain → align → libminimap2`.

For architecture details, see [`docs/ARCHITECTURE_GUIDE.md`](./docs/ARCHITECTURE_GUIDE.md).

## Mandatory before finalizing changes

- **Build via CMake presets**, not raw `cmake -S . -B build`. See [`CONVENTIONS.md`](./CONVENTIONS.md#build--test-commands) for the preset list (`amd-default`, `release`, `profile`).
- **Run `clang-format -i`** on every tracked first-party C/C++/CUDA file (`.c`, `.cc`, `.cpp`, `.h`, `.hpp`, `.cu`, `.cuh`) you modified under `minimap2/`. See [`CONVENTIONS.md`](./CONVENTIONS.md#code-formatting) for the batch command.
- **Match existing code style; minimize comments.** Code should be self-documenting; don't add narrative comments that just describe what the code does. Stay close to the surrounding-file style — don't introduce a different style in an existing module. See [`CONVENTIONS.md`](./CONVENTIONS.md#coding-style) for the full style guide.

## Documentation index

| Area | Document |
|------|----------|
| Build & install | [`BUILD_GUIDE.md`](./BUILD_GUIDE.md) |
| Pipeline architecture | [`docs/ARCHITECTURE_GUIDE.md`](./docs/ARCHITECTURE_GUIDE.md) |
| Profiling | [`docs/PROFILING_GUIDE.md`](./docs/PROFILING_GUIDE.md) |
| Tests | [`tests/README.md`](./tests/README.md) |
| Scripts | [`scripts/README.md`](./scripts/README.md) |
| Staged CLI tools | [`cli/README.md`](./cli/README.md) |
| Versioning | [`docs/VERSIONING.md`](./docs/VERSIONING.md) |
| Nightly perf CI pipeline | [`CLAUDE.md`](./CLAUDE.md) — pipeline scripts, env vars, cron setup, dashboard |

## Nightly performance CI pipeline

The pipeline tracks wall-time performance across presets and GPU platforms nightly. Key scripts are under `scripts/perf_ci/`. See [`CLAUDE.md`](./CLAUDE.md) for full details.

**Build commands (from `CLAUDE.md`):**
```bash
# Standard GPU build (auto-detects arch)
cmake --preset amd-default && cmake --build --preset amd-default -j$(nproc)

# Release build for MI300X (gfx942)
cmake --preset release-gfx942 && cmake --build --preset release-gfx942 -j$(nproc)
```

**Pipeline entry point:** `scripts/perf_ci/submit.sh` (cron on `ctr2-alola-login-01`).

**Dashboard:** https://ubiquitous-train-o3k1r99.pages.github.io/ (AMD SSO required).

**When working on pipeline scripts**, note:
- `benchmark_job.sh` runs CPU thread sweep (t1/t16/t32/t64) + GPU modes per preset
- `append_benchmark_record.py` maps mode names from `all_mode_results.json` → `benchmark_history.json`
- Dataset size is controlled via `MM2_DATASET` env var (default: `preset_data_1pct`)
- Skip redundant runs: `submit.sh` checks if the source commit is already in history; set `MM2_FORCE_RUN=1` to override
