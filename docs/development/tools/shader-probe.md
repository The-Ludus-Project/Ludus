# Shader feasibility probe

See [the handoff](../shader-toolchain-handoff.md) for pins,
commands, independent binding/layout contracts, evidence, and hardware gaps.

The graphics probe uses `probe.lusl`, written in [LUSL](../../modules/tooling/shader-language.md).
`scripts/shader-probe bootstrap` acquires verified host tools; `compile` is offline. It lowers
the source with `luslc`, then writes generated artifacts under `out/`. The native build passes its
`luslc` target; a standalone `compile` uses `./scripts/bootstrap-luslc`. Enable `LUDUS_BUILD_SHADER_PROBE` for the native executable and CTests.
The browser harness consumes generated WGSL through real WebGPU. The test runner
uses the existing Playwright lock. Neither target is installed into Ludus's SDK.

## CPU shader execution

The [CPU graph design](../../architecture/render-graph-authoring.md#cpu-execution-of-a-graph)
uses the same shader sources as the GPU. This development probe checks the first compiler
and invocation boundary without creating a graphics device. It loads **trusted, checked-in
fixtures as native code** in its own test process. It has no option to run project shaders.

From a native source checkout with the [pinned tools](../shader-toolchain-handoff.md#reproducible-tools-and-host-support)
and the host compiler installed, run these commands on macOS arm64 or Linux x86-64.

```bash
./scripts/shader-probe bootstrap
./scripts/bootstrap-luslc
python3 -O tools/shader-probe/test_cpu_shader.py \
    --luslc out/build/host-luslc/tools/luslc/luslc --slangc out/shader-tools/slang/bin/slangc
```

Alternatively, a native tests build with `LUDUS_SLANG_COMPILER` configured registers
`ludus_cpu_shader_probe`. Build `luslc` and run `ctest --test-dir <build> -R '^ludus_cpu_shader_probe$' --output-on-failure`.
The host build and bootstrap require the project toolchain from `./init.sh`.
The probe checks the version in `config/shader_toolchain.json`. Expect five passing tests.
Each test uses temporary output and checks independently specified data before calling an
entry point. The layout checks are deliberately limited to the fixture records.

### Evidence and limitations

These experiments used Slang 2026.1.2 on macOS arm64. The acceptance criterion is a correct native result from existing shader source with no device creation or shader edits. Compilation alone is insufficient.

- The SDK's `shaders/cull.lusl` ran as compiled shader code on the CPU. The four candidates
  produced two visible offsets and the indexed command `[6, 2, 0, 0, 0]`.
- `precision.lusl` imports FoundationMath and multiplies complex pairs. For
  `(1 + 2^-40 + i) * (1 + i)` the real component must be exactly `2^-40`.
  Both `host-callable` and `shader-sharedlib` preserve it. Running disjoint two-lane
  groups in reverse order leaves the intervening records untouched. Bad ranges, offsets,
  sizes, element types and write access are negative controls.
- The SDK `rg2/bound_lusl` and `rg2/bound` fixtures go through the graph build's
  `prepare_sources`, captured closures and `shader_source`. An extra compute entry calls
  the generated `rgEntry` for each vertex or fragment record. Both languages produce
  the expected clip coordinates, varyings and bound material colors. This calls stage
  bodies directly. No pixels are rasterized and no GPU parity is claimed.
- The shared-memory `barriers.lusl` and `atomics.lusl` fixtures diagnose unsupported
  target operations (Slang 36107). A compiler upgrade that changes this result needs a
  numerical execution test before admitting those operations.

Separate compilation trials found that the original `probe.lusl` vertex and fragment
entry points failed on the C++ target with unsupported varying parameters (99999).
Emitting C++ succeeded for compute, but the emitted prelude required `<stdfloat>`
under C++23 on a host whose pinned libc++ lacked that header. The direct
`shader-object-code` target failed for the precision kernel (52006).
Neither limitation affected the two shared-library runs.

For comparison, the same precision shader compiled to SPIR-V and passed local
`spirv-val`. The pinned SPIRV-Cross (`vulkan-sdk-1.4.313.0`, `--cpp`) emitted a
compute body that referenced `samples` and `products` without emitting corresponding
resource declarations. Its support header required GLM, which the tested Ludus
toolchain did not supply. The C++ syntax check stopped at the missing header.
There is no execution result for that route.

Validate host dependencies,
ABI, artifact trust, synchronization and bounds enforcement before using any of these
outputs outside the probe. Linux and Windows execution are unverified in this evidence.
