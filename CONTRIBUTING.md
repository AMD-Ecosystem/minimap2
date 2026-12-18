General process
---------------

1. Fork <https://github.com/AMD-Ecosystem/minimap2>. The rules are in [`CONVENTIONS.md`](CONVENTIONS.md) (layout, build and test commands, formatting, and coding style) and [`AGENTS.md`](AGENTS.md) (pitfalls and architecture summary).
2. Make your changes on a topic branch. Keep your changes focused, run `clang-format -i` on the first-party C/C++/HIP files you touched, and do not modify the git submodules under `external/`.
3. Validate on at least one supported AMD Instinct™ GPU (see below), then open a PR. The PR description follows [`.github/PULL_REQUEST_TEMPLATE.md`](.github/PULL_REQUEST_TEMPLATE.md): what changed, why it was needed and how it was tested.

AMD ROCm requirements for a contribution
----------------------------------------

* Validate on at least one supported AMD Instinct GPU (`gfx942` or `gfx950`).
* Run the documented test suite; do not regress it (632 tests in the GPU build).
* Confirm that the output is unchanged: without GPU options, it must remain byte-identical to upstream minimap2 2.31, and `--gpu-chain-exact --gpu-align` must give the same output as the CPU. The command-line tests in `tests/cli` check both; add a test case there when you change mapping behavior.
* GPU code is HIP compiled with `hipcc` (the chaining `.cu` files included); do not add CUDA-only APIs or headers.
* Test data is generated from real minimap2 runs with `scripts/generate_test_data.py`, not written by hand.

Running tests
-------------

Run tests with the following commands:

```bash
# GPU build and all tests (CPU unit tests, GPU unit tests, command-line tests); needs ROCm 10.0.0 and an AMD Instinct GPU
cmake --preset amd-default && cmake --build --preset amd-default -j$(nproc)
ctest --test-dir out/amd-default/build -j$(nproc) --output-on-failure

# CPU-only tests (no GPU needed)
cmake --preset test-cpu && cmake --build --preset test-cpu -j$(nproc)
ctest --test-dir out/test-cpu/build --output-on-failure

# One test binary with a filter
./out/amd-default/build/tests/gpu/test_gpu --gtest_filter="*GpuChain*"
```
