# Benchmarks

`run.sh` measures what the extension adds to each function call, and what each
optional collector costs, on a call-heavy workload (`workload.php`: per
iteration, three user function calls and one internal call). `app.sh`
measures a request-shaped workload, where most calls are framework-like code
the default settings don't observe.

```bash
bench/run.sh php modules/php_prometheus.so            # 1,000,000 iterations, median of 7 runs
PHP_ARGS="-d zend_extension=opcache -d opcache.enable_cli=1 -d opcache.jit=tracing -d opcache.jit_buffer_size=64M" \
  bench/run.sh php modules/php_prometheus.so
```

The listener is off (`listen=`) so runs don't compete for a port; it does not
touch the hot path either way.

## Results for 0.0.5

Measured on a 2-CPU x86_64 VM, PHP 8.3.6 NTS, without opcache. This VM is
slower than the one used for 0.0.2 (its baseline is 15.9 ns per call, not
11.7) and noisier: rows vary by about ±10–15 ns between runs, so compare rows
of one run, not across runs or versions.

`run.sh`, where every call is an observed application function except
`abs()`, which `functions=app` doesn't observe:

| configuration | ns per call | added ns per call | calls/s | RSS (KiB) |
|---|---:|---:|---:|---:|
| baseline (no extension) | 15.9 | +0.0 | 62,875,234 | 15,792 |
| loaded, enable=0 | 16.1 | +0.2 | 62,051,320 | 15,848 |
| default: self, functions=app, memory + sizes | 130.8 | +114.9 | 7,643,749 | 16,100 |
| leaf, functions=all, no collectors (0.0.4 default) | 120.0 | +104.1 | 8,336,613 | 16,148 |
| self | 140.8 | +124.9 | 7,102,696 | 16,128 |
| inclusive | 127.6 | +111.7 | 7,837,944 | 16,104 |
| leaf, sample_rate=10 | 66.8 | +50.9 | 14,974,243 | 16,172 |
| leaf + duration_histogram | 132.0 | +116.1 | 7,573,408 | 16,140 |
| leaf + collect_cpu | 645.7 | +629.8 | 1,548,685 | 16,032 |
| leaf + collect_memory | 130.1 | +114.2 | 7,687,647 | 16,052 |
| leaf + collect_sizes | 142.3 | +126.4 | 7,027,406 | 16,116 |
| inclusive + histograms + all collectors | 648.1 | +632.2 | 1,542,986 | 16,076 |

`app.sh`, a request-shaped workload (`app/app.php`): per iteration, one
application function calling eight small built-ins, a regex and a library
function under `vendor/` (0.0.6, where the regex isn't observed by default;
0.0.5 added 353 ns):

```bash
bench/app.sh php modules/php_prometheus.so
```

`entrypoints.sh` measures what an entrypoint adds to a request
(`entrypoint.php`: per iteration, a dispatcher calls a controller through a
callable, and the controller makes 10 calls). On the same VM, 0.3.0, PHP 8.3.6:

```bash
bench/entrypoints.sh php modules/php_prometheus.so     # 200,000 requests, median of 7 runs
```

| configuration | ns per request | added ns per request |
|---|---:|---:|
| default, no entrypoints | 1516 | +0 |
| entrypoints, entrypoint_cpu=0 | 1636 | +120 |
| entrypoints, entrypoint_cpu=1 (the default) | 2072 | +556 |

`run.sh`'s `collect_cpu` rows (0.4.0, same VM): every call in the workload
is fast, so with the default `cpu_min_duration` the CPU clock is never read
and `collect_cpu` costs nothing more; with `cpu_min_duration=0` it reads the
clock on every call, as 0.3.0 did:

| configuration | ns per call | added ns per call |
|---|---:|---:|
| leaf, functions=all, no collectors | 96.9 | +85.3 |
| leaf + collect_cpu (cpu_min_duration=0.001) | 93.0 | +81.4 |
| leaf + collect_cpu, cpu_min_duration=0 | 452.7 | +441.1 |

`connections.sh` measures what the connection hooks add to a connect
(`connect.php`: local TCP connects and accepts). Same VM, 0.4.0; rows vary by
about ±1 µs between runs:

```bash
bench/connections.sh php modules/php_prometheus.so      # 20,000 connects, median of 7 runs
```

| configuration | ns per connect | added ns per connect |
|---|---:|---:|
| baseline (no extension) | 12598 | +0 |
| default, connections=0 | 11910 | -688 |
| default (connections=1) | 13571 | +973 |

`clients.sh` measures what the client operation hooks add to an operation
(`client.php`: SQLite queries through PDO, an extension's method, and
commands through the Predis stand-in of the tests, a library's method under
`vendor/`; no server). Same VM, 2.0.0, PHP 8.3; rows vary by about ±50 ns:

```bash
bench/clients.sh php modules/php_prometheus.so          # 100,000 operations of each kind, median of 7 runs
```

| configuration | ns per PDO query | added | ns per Predis command | added |
|---|---:|---:|---:|---:|
| baseline (no extension) | 1614 | +0 | 58 | +0 |
| default, queries=0 | 2234 | +620 | 73 | +15 |
| queries=1 | 2343 | +729 | 205 | +147 |
| queries=1, query_fingerprint=1 | 2286 | +672 | 204 | +146 |
| type=api (top 10) | 2312 | +698 | 210 | +152 |

With `queries = 0` the PDO query is still observed as a function of the
`db` category; the operation itself adds the difference, about 110 ns, and
130 ns for a library's command, which is not observed otherwise.

`run.sh`'s entrypoint rows (0.3.0) are the per-call cost of looking for a
dispatcher with `entrypoint_callers` set: 95.9 ns per call where the default
measured 87.5 in the same run, and 97.5 when every call's caller is a
dispatcher, so its call site is read too.

`run.sh`, `app.sh` and `contention.sh` need 7.3 or newer (`hrtime`); on 7.4
the default configuration added 105.6 ns per call on this machine (`run.sh`,
0.0.5). `app.sh` needed PHP 8 before 0.5.0 (`str_contains`); its workload now
uses `strncmp` and `strpos`, which cost the same.

| configuration | ns per iteration | added ns |
|---|---:|---:|
| baseline (no extension) | 556 | +0 |
| default: self, functions=app, memory + sizes | 686 | +130 |
| functions=all, leaf, no collectors (0.0.4 default) | 1,505 | +949 |

## Memory per worker

`memory.sh` starts php-fpm with 4 static workers twice, with the extension on
and with `enable = 0`, on an app calling a given number of functions inside
one entrypoint, and prints the difference in each worker's `Private_Dirty`
and `Rss` (`/proc/<pid>/smaps_rollup`), and the shared block's size.

```bash
bench/memory.sh /usr/sbin/php-fpm8.3 modules/php_prometheus.so 2000 400
PP_INI="-d php_prometheus.type=api" bench/memory.sh /usr/sbin/php-fpm8.3 modules/php_prometheus.so
```

1.7.0 against 1.6.0, same VM, PHP 8.3.6, `Private_Dirty` per worker:

| App | Settings | 1.6.0 | 1.7.0 |
|---|---|---:|---:|
| 10 functions, 50 requests | defaults | 2,888 KiB | 109 KiB |
| 10 functions, 50 requests | `type = api` | 3,139 KiB | 112 KiB |
| 2,000 functions, 400 requests | defaults | 2,941 KiB | 253 KiB |
| 2,000 functions, 400 requests | `type = api` | 3,195 KiB | 492 KiB |
| 2,000 functions, 400 requests | `type = worker` | 3,196 KiB | 490 KiB |

In 1.6.0 most of it was the counts held between flushes: a full slot copy
for every slot, allocated at startup. Per-call time was unchanged (within
the VM's noise).

## Contention between workers

`contention.sh` forks N processes that share the extension's block, as php-fpm
workers do, and each calls the same small function in a loop; it prints ns per
call. `contention-fpm.sh` runs php-fpm with N static workers and N concurrent
clients on one endpoint making 5,000 calls of one function per request, and
prints latency and worker CPU per request. Both compare `flush_interval = 0`
(an atomic add per counter per call, the 0.4 behaviour) with `1000`.

```bash
bench/contention.sh php modules/php_prometheus.so          # 2,000,000 calls per worker, median of 5 runs
bench/contention-fpm.sh php-fpm modules/php_prometheus.so  # nproc workers, 300 requests per client
```

0.5.0, the same 2-CPU VM, PHP 8.3.6 NTS (4 workers on 2 CPUs share the cores:
the baseline doubles too):

| workers | no extension | flush_interval=0 | flush_interval=1000 |
|---:|---:|---:|---:|
| 1 | 15.4 | 129.2 | 98.9 |
| 2 | 20.2 | 401.6 | 140.0 |
| 4 | 44.2 | 823.5 | 201.6 |

php-fpm 8.3.6, 2 workers, 2 clients x 300 requests (the clients run on the
same 2 CPUs; two runs, so the spread shows):

| configuration | p50 (µs) | p99 (µs) | worker CPU per request (µs) |
|---|---:|---:|---:|
| no extension | 104–121 | 314–327 | 83–100 |
| flush_interval=0 | 1,841–2,163 | 3,119–3,672 | 1,783–1,983 |
| flush_interval=1000 | 511–736 | 782–1,300 | 500–717 |

With one worker, `flush_interval` changed nothing measurable in php-fpm
(744 µs p50 against 773). On more cores the gap grows with the number of
workers calling the same functions. Not measured here: PHP 7.4 (no 7.4 build
on this VM; the scripts run on it unchanged) and machines with more than 2
CPUs.

## Reading the numbers

- **Per observed call, the 0.0.5 default costs a little more than 0.0.4's**
  (`self` mode, and the memory and size collectors at about 10 ns each), but
  **far fewer calls are observed**: only your own functions and categorized
  built-ins where code waits. On the request-shaped workload the added time
  is about a seventh of 0.0.4's (a third in 0.0.5, which still observed the
  regex). A request's added time is its number of observed calls times about
  100 ns; `sample_rate=10` brings that down to about a third (every call is
  still counted; 1 in 10 is timed).
- **A call that isn't observed still costs a few ns**: once any observer is
  registered, the engine checks every call for handlers (about 7 ns on PHP
  8.3), and on PHP 8.1 built-ins pass through the `zend_execute_internal`
  wrapper (about 11 ns).
- **Where the time goes** (`perf record` on the workload): 47% is the two
  `clock_gettime(CLOCK_MONOTONIC)` reads, which cost 21 ns each on this VM
  through the vDSO; 20% is the end handler (finding the frame, the name-cache
  lookup, three relaxed atomic adds and one store); 5% is building the function's cache
  key; 5% the begin handler; the rest is the engine's own observer
  bookkeeping. The clock is the floor: reading the CPU's timestamp counter
  directly could halve it, but needs calibration and per-machine checks. That
  is left for a later version, if measurements on real hardware call for it.
- **Reading the CPU clock costs about 350 ns per call**, because the thread
  CPU clock is not in the vDSO: two real syscalls. Since 0.4.0 `collect_cpu`
  reads it only for functions averaging `cpu_min_duration` (1 ms), where it is
  under 0.05% of the call.
- **`collect_memory` and `collect_sizes` cost about 10 ns each**, which is why
  they are on by default now that far fewer calls are observed; **a histogram
  about 16 ns** (one more atomic add and the bucket search), and 17 series per
  function, which is why it stays off.
- **Memory**: about 300 KiB of RSS for one process (the per-thread call stack
  and name cache), plus the 692 KiB shared block (0.4.0), which is shared by every
  worker.
- **`enable=0` costs nothing**: no hook is registered, so the engine runs its
  normal, non-observer code paths.

Contention is not in this benchmark: it runs one process. With many workers
calling the same hot function, the atomic adds on that function's cache line
cost more; see section 5 of [docs/design.md](../docs/design.md).
