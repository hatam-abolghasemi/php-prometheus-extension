# Architecture tour

One observed call, from the engine to a line on `/metrics`, and the files it
passes through. The why of each step is in [design.md](../design.md); this
page is the map.

## The files

| File | Job | Runs in |
|---|---|---|
| `src/php_prometheus.c` | module entry: settings (`ini_*`, `apply_type()`, the `type_defaults` table), MINIT/MSHUTDOWN, RINIT/RSHUTDOWN, the startup line | PHP processes |
| `src/pp.h` | the one internal header: limits, the shared layout (`pp_slot`, `pp_counts`, `pp_header`), the parsed config (`pp_cfg`), per-thread state (`PPG`) | everywhere |
| `src/pp_hooks.c` | the hot path: observer and `zend_execute_ex` backends, the shadow stack, `pp_begin`/`pp_end_fn`, entrypoints, flush (`pp_flush`) | PHP processes, every observed call |
| `src/pp_names.c` | display names, globs, categories, the per-thread name cache (`pp_resolve_slow`, `pp_cache_grow`), pair slots (labelled, caller) | PHP processes, cache misses only |
| `src/pp_shm.c` | the shared block: creation, lock-free slot claim (`pp_shm_claim`), the pid table, the fork flag | PHP processes |
| `src/pp_detect.c` | the process manager (from the SAPI) and the framework (a loaded main class) for `php_prometheus_info`; reports, never chooses | startup, and each request end until a framework is found |
| `src/pp_log.c` | errors worth a line: the crash handler that records a dying process's call and entrypoint, and the lines the listener writes for it, repeats as a count | PHP processes, when they crash; listener |
| `src/pp_runtime.c` | errors, GC, autoload, runs (`run_metrics`, `linger`), worker lifecycle | PHP processes, on those events |
| `src/pp_conn.c` | connects, curl transfers and open connections by target | PHP processes, connect calls and transfer ends |
| `src/pp_client.h`, `src/pp_client.c` | client operations: which function is which client's operation (`pp_client_kind`), the stack of operations in progress (`pp_client_begin`/`pp_client_end`), their slots and error slots, client objects, property reads (`pp_prop`) | PHP processes, client operations |
| `src/pp_query.c` | SQL: the scanner, prepared statements, transactions, SQLSTATE errors, fingerprints | PHP processes, SQL calls |
| `src/pp_redis.c` | Redis: phpredis and Predis commands, databases, misses | PHP processes, Redis commands |
| `src/pp_queue.c` | RabbitMQ (amqp, php-amqplib) and Kafka (rdkafka): messages, handling, redeliveries | PHP processes, queue operations |
| `src/pp_listener.h` | what the two listener files share: limits, `conn_t`, `out_t`, families | listener |
| `src/pp_http.c` | the listener process: fork, lifetime pipe, bind, `poll`, HTTP, the token check | listener |
| `src/pp_scrape.c` | the exposition: snapshot, top N ranking (`rank_top`), recycling idle slots, every metric family, streamed step by step (`pp_scrape_step`) | listener |

## A call's path

1. **Startup (MINIT).** Settings are read once and checked; the `type`'s
   values are applied where php.ini didn't set a value. The shared block is
   mapped (`pp_shm_create`), sized from the settings: regions for functions,
   entrypoints, targets and client operations exist only when their
   collectors are on.
   The listener is forked (`pp_http.c`). Then the hook is registered: an
   observer (`pp_observer_init`) on PHP 8, a `zend_execute_ex` wrapper on
   PHP 7 and on 8.1.0 to 8.1.2. With `enable = 0`, none of this happens.
2. **First call of a function in a thread.** The engine asks the observer
   once per function whether to observe it. `pp_resolve_slow` builds the
   display name, applies `functions`, `exclude_paths`, `include`, `exclude`
   and the categories, claims a slot with a CAS on its state (or uses the
   category's `other` slot), and caches the answer in the thread's name cache
   by the function's key. Unobserved functions get no handler: they cost the
   engine's own check only.
3. **Every observed call.** `pp_begin` pushes a frame on the thread's shadow
   stack: start time, memory, the slot. `pp_end_fn` pops it, computes the
   duration (self, leaf or inclusive), and adds to the slot's counters
   (`observe`): with `flush_interval` on, into the thread's private copy
   (`acc()`, a packed `pp_delta`), else with relaxed atomic adds into the
   shared slot. Entrypoint, caller and labelled slots are added to on the
   same end, when their collectors are on. Connects and client operations
   have handlers of their own (`pp_begin_any`/`pp_end_any`), which run
   whether or not the function is observed: a client library under
   `vendor/` is not.
4. **Request end (RSHUTDOWN).** `pp_flush` adds each touched copy to its
   shared slot and clears the list. Workers whose requests never end
   (Swoole, RoadRunner, consumers) flush on the hot path every
   `flush_interval` ms instead.
5. **Scrape.** The listener accepts `GET /metrics`, takes a snapshot of the
   live slots, ranks the top N when `function_metrics = top`, recycles idle
   slots when the table is nearly full, and streams every family from the
   shared block through a fixed buffer, without allocating.

## Shared memory

One `MAP_SHARED|MAP_ANONYMOUS` block per process group, made before the
workers fork, so every worker and the listener see the same counters. Its
layout (header, hidden `other` slots, then regions of 512-byte slots, then
the optional tables) is in [design.md section 4](../design.md#4-shared-memory-layout),
with the size of each region. What to remember when changing it:

- A slot is `pp_counts` (everything a call adds to; also the unit a worker
  copies between flushes) followed by its identity and name. A field a call
  adds to goes into `PP_COUNT_FIELDS`, before `buckets`, which stays last so
  a copy without a histogram can stop before it.
- A slot is published with a release store of its state and read with an
  acquire load; claims never block. A killed worker can't leave a lock held.
- Any change to the layout bumps `PP_SHM_VERSION` in `pp.h` and is listed in
  the CHANGELOG. The block is never shared between versions (it lives and
  dies with its process group), but the listener refuses a block whose
  version or magic differs, and the number tells a reader of a core dump
  which layout it holds.
- Pages cost memory only once written. A region or table whose collector is
  off takes no room in the block at all; one that is on but unused maps
  pages that cost nothing.

## Per-thread state

`PPG(...)`: the shadow stack, the name cache, the flush copies, the
connection list, the operations in progress and the client tables. Everything is allocated at the thread's
first request or at its first use, never per call; the big tables are
mapped (`pp_lazy_alloc`) so only the pages written cost memory. Sizes:
[design.md section 5](../design.md#5-the-hot-path).

## The listener

A child forked at MINIT, possibly from a multi-threaded process (FrankenPHP,
ZTS Apache). After the fork only async-signal-safe calls are safe, so
`pp_http.c` and `pp_scrape.c` use raw syscalls only: no `malloc`, no stdio,
no `printf`; numbers are formatted by hand. It holds the read end of a pipe
whose write end every PHP process inherits: when the last one exits, `read()`
returns EOF and the listener exits too. It drops to `php_prometheus.user`
when PHP starts as root. Details: [design.md section 7](../design.md#7-the-listener).
