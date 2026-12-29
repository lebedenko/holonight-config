# Development

Before changing appearance contracts, retaining local schema ownership, read the umbrella theme usage rules
([coordinated checkout](../docs/design/theme-usage.md) · [standalone](https://github.com/lebedenko/holonight/blob/main/docs/design/theme-usage.md)).

`task build` and `task test` call CMake and CTest directly. Install dependencies first;
CMake reports missing packages and never downloads them. Use `cmake --preset dev
-DCMAKE_PREFIX_PATH=/path/to/prefix` for an additional installed provider prefix.
The development preset enables tests; `release` stages optimized builds.
clangd uses `build/dev/compile_commands.json`.

`task format` uses the pinned image. `task check` is the acceptance gate: fresh provider
builds, build, tests, format, static analysis, applicable QML checks and REUSE.
`task check:integration` adds Release staging and project runtime checks. GitHub invokes
the same launcher with `integration`; no additional validation is hidden in the workflow.
The only host launcher prerequisites are Python 3, Git, tar and Docker, plus Task for aliases.
Builds and clang-tidy use all available CPUs by default (`nproc` inside the container).
Set `JOBS=4 task check` to override the job count. Native component builds use Ninja
defaults; use `CMAKE_BUILD_PARALLEL_LEVEL=4 task build` to limit those.
Image, tool versions and the selected job count appear in the acceptance log. Logs and fresh builds stay under
ignored `build/acceptance/`; downloaded sources are reused under `build/sources/`.

Standalone checks automatically acquire the exact sources in `scripts/ci/providers.json`.
For simultaneous provider/consumer development, explicitly run
`task check -- --siblings /path/to/umbrella`. This uses current sibling files, including
edits. Final umbrella integration uses its gitlinks; never substitute sibling mode for it.
Provider sources are built with ordinary CMake into a disposable prefix. QMarkdown is
an independently installed package in the shared image and is not owned by our installer.

Routine fixes need tests and a commit explanation. Substantial designs use one SDD;
cross-project work uses one umbrella contract note. Keep execution logs out of Git.

## Configuration benchmarks

The [remediation design](docs/sdd/config-remediation.md) covers source indexing, storage
and regression criteria. Native checks used toml++ 3.5.2 and pinned container checks used
3.5.1. Discovery still uses pkg-config without a new version constraint.

```sh
cmake -S . -B build/bench -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DHOLONIGHT_CONFIG_BUILD_BENCHMARKS=ON
cmake --build build/bench --target config_benchmark
build/bench/config_benchmark | tee build/bench/results
```

Commit `68b58ed` adds the benchmark to the original `b1add5e` implementation.
Run both revisions on the same idle machine with the same toolchain and filesystem.
The benchmark reports median microseconds per operation after one warm-up and seven
measured samples. The key count describes dense assignments alongside a fixed Unicode
multiline value, a named table and an ordered collection. Batch edits change every tenth key.
The save column includes locking, replacement and sync. Appearance decoding uses a complete
v2 document. Lookup and appearance samples repeat short calls to reduce timer noise.
The target is opt-in, uninstalled and outside timing-sensitive CI checks.
