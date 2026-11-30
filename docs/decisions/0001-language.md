# 0001: Write it as a C extension

Status: proposed. Date: 2026-11-30.

## Context

The tool must see every function call of any PHP application, whatever its
framework and process manager, with under about 100 ns added per call, no
allocation on the hot path, and no change to the application. It must load
into php-fpm, Apache, CLI, Swoole, RoadRunner and FrankenPHP alike.

What decides the question is where the code runs. To see every call, code has
to run when the engine enters and leaves a function. Only three places allow
that: inside the engine (an extension), inside the application's own PHP code,
or outside the process (the kernel or another process reading its memory).

## Options

### C extension (chosen)

- The Observer API and the hooks it builds on (`zend_execute_internal`,
  `gc_collect_cycles`, `zend_autoload`, the error observer) are C function
  pointers and C structs. A C extension uses them directly, with no binding
  layer to keep in step with four PHP versions.
- It is the format every SAPI loads the same way: `extension=` in php.ini.
  This is the only option that meets the "no matter the process manager" rule
  without per-runtime work.
- Hot path: plain loads, stores and atomics on memory we lay out ourselves.
  Nothing adds cost between us and the engine.
- Build: `phpize && ./configure && make`. Packagers, PECL and PIE know this
  path. No toolchain beyond the compiler PHP itself was built with.
- Cost: memory safety is on us. Mitigations: a small codebase (target 1,500 to
  2,000 lines), no allocation after startup on the hot path or in the
  listener, fixed-size structures everywhere, `-Wall -Wextra -Werror`,
  AddressSanitizer and UndefinedBehaviorSanitizer jobs in CI, and tests for
  every engine interaction.

### Rust extension (ext-php-rs or hand-written bindings)

- It loads into PHP the same way as C, so it is technically possible.
- The parts that carry the risk are the engine interactions: observer
  handlers, `execute_data` frames, function-pointer chaining, the fork in a
  multi-threaded process. All of them are `unsafe` FFI in Rust too. Rust's
  safety covers our own data structures, which are the simple part here:
  fixed arrays and atomics.
- It adds a second toolchain, binding generation per PHP version and ZTS/NTS
  variant, and a larger `.so`. It depends on how well the binding crate tracks
  new PHP internals, which risks lagging behind each PHP release.
- Verdict: more moving parts for little safety gained where it matters. We
  revisit if the codebase grows beyond what one person can audit.

### Pure PHP (userland)

- PHP code cannot observe calls it does not make. Seeing every function means
  wrapping each one: by code generation, by `declare(ticks)` (which fires per
  statement, not per call), or by AOP-style rewriting at autoload time.
- Every wrapper is itself a PHP function call, costing hundreds of
  nanoseconds to microseconds, far over the budget.
- Internal functions (`json_decode`, `curl_exec`, `PDO::query`) cannot be
  wrapped at all without changing every call site.
- Aggregation across workers needs APCu or Redis, which is the same problem
  the existing PHP Prometheus client libraries solve with those backends.
- Verdict: fails on coverage and overhead.

### Go

- A Go library built as a C-shared object can be loaded by `dlopen`, but not
  as a working PHP extension under fork-based process managers. The Go runtime
  starts threads at load time, and `fork()` copies only the calling thread. In
  every php-fpm, Apache prefork or Swoole worker, the Go runtime would be
  broken. The runtime's memory (several MiB per process) and its garbage
  collector also break the hot-path rules.
- FrankenPHP supports PHP extensions written in Go
  (https://frankenphp.dev/docs/extensions/), but they are compiled into a
  custom FrankenPHP binary as Caddy modules. That ties the tool to one runtime,
  the opposite of the goal.
- Verdict: works only inside FrankenPHP. Rejected.

### eBPF on PHP's USDT probes, or uprobes

- No code inside PHP at all, which is attractive.
- PHP fires its `function__entry`/`function__return` probes only when it was
  built with `--enable-dtrace` and runs with `USE_ZEND_DTRACE=1`. As far as we
  know, most distribution and official Docker builds have dtrace off; we have
  not checked every distribution.
- Each probe hit traps into the kernel, which costs roughly a microsecond per
  hit. That is about 10 times the per-call budget, on every call.
- It needs root or `CAP_BPF`/`CAP_PERFMON` on the host or node, a privilege
  most PHP deployments, and most Kubernetes pods, do not and should not have.
- Exception and exit outcomes are not in the probe arguments.
- Verdict: a good fit for occasional deep profiling, not for always-on metrics.

### External sampling profiler (reading process memory, e.g. phpspy-style)

- It reads the engine's frames from outside the process at a sample rate,
  using `process_vm_readv` or ptrace.
- It gives statistical time per function, but no exact call counts, no
  outcomes and no histograms. It needs ptrace privileges and depends on the
  layout of engine structs for each PHP version.
- Verdict: a different tool, for profiling rather than metrics.

## Decision

C extension, using the Observer API on PHP 8.1+, plus `zend_execute_internal`
for internal functions on 8.1 only (the 8.1 observer does not observe internal
functions; verified in php-src).

## Consequences

- We own memory safety. CI runs ASan and UBSan builds, and the hot path and
  listener allocate nothing after startup.
- One codebase covers every SAPI. No per-runtime code exists, by rule.
- Releases ship prebuilt `.so` files for each PHP minor × NTS/ZTS ×
  amd64/arm64, built by a tag-driven GitHub Actions workflow, so users don't
  need a compiler.
