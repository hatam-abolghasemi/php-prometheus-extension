# What it costs, and how it differs from a profiler

This page puts the extension's cost in one place: what it is (and isn't), what
each part costs per call, what that means for a request, and which settings
change it.

Two kinds of numbers are used, and each is marked:

- **measured**: from `bench/` (PHP 8.3.6 NTS without opcache, a slow, noisy
  2-CPU x86_64 VM; one process unless a row says otherwise). See [bench/README.md](../bench/README.md).
  A faster machine is cheaper.
- **estimate**: worked out from what the code does, not measured yet. Treat
  these as an order of magnitude.

## Not a profiler

A profiler and this extension hook the same place, PHP's function calls, and
both time them. What they do with the timing is different:

| | Profiler (Xdebug, SPX, Blackfire, Excimer) | This extension |
|---|---|---|
| Output | one execution's call tree or flame graph | counters and gauges per function name, scraped by Prometheus |
| Call graph (who called whom) | yes | no: one series per function, whatever called it |
| What it sees | everything, built-ins and libraries included | your own functions and the I/O calls (`db`, `cache`, `http`, …) by default |
| When it runs | on demand, for a request or a session | always, in production |
| Overhead | too high to leave on | about 100 ns per observed call (below) |
| Answers | why was **this** request slow? | is `X` slower this week, how often is it called, how often does it fail? |

A profiler is the microscope for one execution; this is the dashboard for all
of them. They complement each other: the metrics tell you which function got
slower, a profiler tells you why.

## Per call

| Part | Cost per observed call | Kind | Why |
|---|---:|---|---|
| Base: hooks, two clock reads, three atomic adds, one store | ~115 ns (8.3), ~106 ns (7.4) | measured | nearly half is the two `clock_gettime(CLOCK_MONOTONIC)` reads, 21 ns each through the vDSO on that VM |
| `collect_memory` | ~10 ns | measured | reads a field of the Zend heap, no syscall |
| `collect_sizes` | ~10 ns | measured | type and length of up to 16 arguments and the return value |
| `duration_histogram` | ~16 ns | measured | one more atomic add and a bucket search |
| `collect_cpu` | ~350 ns or more | measured | the thread CPU clock is **not** in the vDSO: two real syscalls; more on VMs and kernels with Spectre/Meltdown mitigations |
| A call that isn't observed | ~7 ns (8.3), ~11 ns built-ins (8.1), 4–6 ns (7.x) | measured | the engine's observer check, or the 7.x wrapper |
| `enable = 0` | 0 | measured | no hook is registered |
| `entrypoint_callers` set | ~8 ns, ~10 ns when every call's caller is a dispatcher | measured | finding the caller: one name-cache lookup per frame up to the first user function |
| Function calls per request (entrypoints on) | ~1 ns | estimate | one add to the open entrypoint's frame, in the thread's own memory |
| `caller_categories` (on with any type) | about one more add per call of those categories, ~20 ns | estimate | the caller is already known (the frame below); one name-cache lookup for the pair and one more slot add, on database, cache and HTTP calls only |
| `queries` (on with any type) | about 110 ns per client operation (a query, a command, a publish): +109 ns per PDO `query()`, +132 ns per Predis command; nothing for calls that are not operations | measured (`bench/clients.sh`, PHP 8.3) | two clock reads, the caller, the operation's parsing (a direct query's SQL up to its first table), a slot lookup |
| `query_fingerprint` (off) | 0 for SQL already seen (a lookup by the string's own hash); ~0.3 µs per query whose SQL text is new (values written into it) | measured (SQLite, PHP 8.3) | normalizes and hashes the statement; once per `prepare()` |
| `entrypoint_liveness` | 0 per function call; two atomic operations per entrypoint call | by design | a compare-and-swap to take an in-progress entry at the start, one to free it at the end, and a clock read for the end time |
| `worker_lifecycle` | 0 per function call; two atomic writes per outermost entrypoint call | by design | units and memory of the process's own entry |
| `run_metrics`, `linger` | 0 per call | by design | a few writes at request start and end; the linger is a sleep after the run, polled every 20 ms until the scrape when `linger_until_scraped` is on; the framework is looked for at request end, at most 16 times per thread |
| `function_metrics = top` | 0 per call | by design | the same slots as `1`; the listener picks the top ones at each scrape, one pass over the function table |
| Contention: many workers calling one hot function | ~50–200 ns per atomic add instead of ~5, so up to ~150–600 ns more per call | estimate | every worker adds to the same slot, so its cache line moves between CPU cores; not in `bench/` yet, which runs one process |

The defaults (memory, sizes and CPU on, histograms off) were chosen from
this table: the cheap collectors are on, and so is CPU, because
`cpu_min_duration` keeps its syscalls to functions averaging 1 ms or more;
the 17 extra series of the histograms are not.

## Per request

A request's added time is roughly **its number of observed calls × ~100 ns**,
plus a few ns for each call that isn't observed.

| Request | Added time | Kind |
|---|---:|---|
| 200 observed calls, defaults | ~0.02–0.03 ms | estimate |
| the same with `collect_cpu = 1` | about the same: fast functions skip the CPU clock (`cpu_min_duration`); each function averaging 1 ms or more adds ~0.35 µs per call | measured per call (`bench/run.sh`) |
| a loop calling one small app function 100,000 times, defaults | ~10 ms | estimate |
| the same with `collect_cpu = 1` | ~10 ms (~45 ms with `cpu_min_duration = 0`) | measured per call |
| `bench/app.sh` iteration (one app function, eight built-ins, a regex, a library call) | +130 ns on 556 ns | measured |
| an entrypoint (`entrypoint_callers`), `entrypoint_cpu = 0` | ~0.1 µs | measured (`bench/entrypoints.sh`) |
| an entrypoint's CPU time (`entrypoint_cpu = 1`, the default) | ~0.4 µs more: two syscalls per request, not per call | measured |
| a connect (`connections`, on) | ~1 µs, against ~12 µs for a local TCP connect and far more for a remote one | measured (`bench/connections.sh`) |
| a curl transfer (`connections`, on) | three `curl_getinfo()`/`curl_errno()` calls | not measured; next to network time |

Against a request of 50 to 200 ms, the defaults are noise. What makes the
extension expensive is a hot loop over a small function of your own;
`collect_cpu` doesn't multiply it, because of `cpu_min_duration`.

## Memory

Measured with `bench/memory.sh`: php-fpm, 4 static workers, each worker's
`Private_Dirty` from `/proc/<pid>/smaps_rollup` with the extension on, minus
the same with `enable = 0`.

| App | Settings | Per worker | Shared block (once per group) |
|---|---|---:|---:|
| 10 functions, 50 requests | defaults | ~110 KiB | 2.4 MiB |
| 10 functions, 50 requests | `type = api` | ~110 KiB | 2.7 MiB |
| 2,000 functions, 400 requests | defaults | ~250 KiB | 2.4 MiB |
| 2,000 functions, 400 requests | `type = api` or `worker` | ~500 KiB | 2.7 MiB |
| 2,000 functions, 400 requests | `type = worker`, `duration_histogram = 1` | ~750 KiB | 2.7 MiB |

Per worker, the memory follows use: the name cache starts small and grows
with the functions seen; the counts held between flushes (`flush_interval`)
take only the counters, and the histogram buckets only when a histogram is
on; the connection, statement and fingerprint tables are made at their first
use. The shared block's size is `php_prometheus_shm_bytes`; its pages take
memory only once a slot in them is used.

## PHP 7 and PHP 8

Measured on the same machine, the two cost about the same per call: ~106 ns on
7.4, ~115 ns on 8.3, and 4–6 ns for an unobserved call on 7.x.

The differences are elsewhere:

- On 7.x the extension wraps `zend_execute_ex`, as Xdebug and Tideways do.
  Every call runs one C function deeper, so very deep recursion reaches the C
  stack limit sooner (a PHP fatal error, not a crash), and the JIT doesn't exist. On 8.x the Observer API keeps
  the engine's normal call path and the JIT. The exception is 8.1.0 to 8.1.2,
  which use the PHP 7 backend by default to avoid an engine crash ([runtimes](runtimes.md#php-810-to-812)): they pay what 7.x pays, and the JIT turns itself off
  there.
- On 7.x every user function call passes through the wrapper, observed or
  not. On 8.x the engine asks once per function whether to observe it.
- PHP 7.4 has had no security fixes since November 2022.

So: the extension works on 7.x at about the same cost, but if you have the
choice, run it on PHP 8.

## Making it cheaper

In order of effect:

1. **Observe fewer calls.** Keep `functions = app` (the default). If a small
   function of yours runs in a hot loop, add it to `exclude`, or use `include`
   to give series only to the functions you care about.
2. **`sample_rate = N`**: time 1 call in N; every call is still counted.
   `sample_rate = 10` about halved the measured cost per call (`leaf` mode).
3. **`collect_cpu = 0`** if even the functions averaging 1 ms or more are
   too many to afford two syscalls each, or raise `cpu_min_duration`.
4. **Turn off what you don't read**: `collect_sizes`, `collect_memory`,
   `last_duration`.
5. **`enable = 0`** where you don't want it (one-shot CLI commands): zero
   cost.
6. **Keep `flush_interval` on** (1000, the default): counts are
   added privately and flushed at request end, so workers on several cores
   don't fight over the same counters (two workers on one function: 140 ns
   per call instead of 402).

## Trade-offs, chosen on purpose

- **Metrics, not traces.** Nothing is kept per request, so memory stays fixed
  and nothing grows with traffic, but "this slow call happened inside that
  request" is not answered. A tracer or a profiler is for that.
- **Shared counters, added to per call or per request.** Every worker adds to
  one slot per function, so a scrape is a plain read and memory doesn't grow
  with the worker count. With `flush_interval = 0` each call adds with
  atomics, which costs contention on hot functions under several workers;
  with it on, each worker adds privately and flushes at request end, which
  costs freshness in long-running workers.
- **Memory peak sampled at function boundaries.** An exact per-call peak would
  break the application's own `memory_get_peak_usage()` or cost far more than
  the budget, so the peak is a lower bound. Retained memory is exact.
- **CPU time only for slow functions.** Wall time is two vDSO reads; CPU
  time is two syscalls, so with the default `cpu_min_duration` (1 ms) it is
  read only for functions that average that long. `wall - cpu` (waiting) is
  there for the functions where it matters.

How each of these works: [design.md](design.md), sections 5, 6 and 9.
