# Resource ledger

What the extension holds and spends, what each item buys, and the
objections written down for what was kept. [Rule 4](rules.md#4-pay-as-you-go)
applies: an entry without a reason is a bug to fix, and a change that adds
an entry adds its reason here. The sizes themselves live in
[design.md](../design.md) (sections 4 and 5) and the per-call costs in
[cost.md](../cost.md); this page holds the verdicts.

Measured with `bench/memory.sh` (php-fpm, 4 workers, `Private_Dirty`
from `smaps_rollup`), `bench/run.sh` (ns per call) and the listener's own
`php_prometheus_scrape_duration_seconds`, on PHP 8.3, unless noted.

## Per PHP process or thread

| What | Size | Verdict |
|---|---|---|
| Flush copies (`flush_interval`, on by default) | 112 B per slot counted between flushes (248 with a histogram on) + a 4 B index per slot, mapped, written only for slots counted | **Shrunk in 1.7.0.** Until 1.6.0 each thread held a full 512 B slot per slot of the table, allocated at startup: about 2.9 MiB per php-fpm worker at the defaults whatever the app did. Now ~110 KiB for a small app, ~250–500 KiB for one calling 2,000 functions. Kept because it turns per-call atomic adds into plain adds (140 ns instead of 402 with two workers on one function) |
| Name cache | starts at 1024 × 24 B, doubles at a safe point when half full, up to 65,536 entries (1.5 MiB) | **Made to grow in 1.7.0.** It was allocated at its largest (384 KiB at the defaults) and spread by hashing, so most pages were touched. Kept because it makes every call after the first a lookup instead of a name build. **Limit raised in 2.1.3**: functions that are not observed take an entry too, and a worker that saw over about 13,000 of them built names again at every call (5.7 µs instead of 0.3). Only such a worker grows past the old limit |
| Error slots | 32 × 24 B per thread | **Added in 2.1.3.** The slot of each error level and exception class per entrypoint: a notice costs a lookup instead of a search of the whole function table (0.2 µs instead of 20 when it is full) |
| Shadow stack | `max_stack` (512) × 120 B, mapped | **Kept.** Only the pages as deep as calls go are written. The entrypoint fields sit in every frame; splitting them out would save a few KiB at most and add a second stack to keep in step |
| Connection list | 256 × 72 B, mapped at the first connect | **Made lazy in 1.7.0**: a worker that never connects holds none |
| Operations in progress | 16 × 272 B, at the first operation | **Added in 2.0.0.** The entry holds what the arguments said, since a user function's frame is gone by its end on the execute backend. 16 because nesting is rare (an operation inside another's callback); a 17th is not counted |
| Client slot cache, client objects | 512 × 16 B + 64 × 168 B, mapped at the first operation | **Added in 2.0.0** (the slot cache was the query cache). Direct-mapped: a collision re-reads a target or a database (a Predis client's parameters, a Kafka topic's name), never a wrong count, except a Redis database selected on a connection whose entry was taken since: its operations count under database 0 until it selects again |
| Prepared statements | 256 × 176 B, mapped at the first prepare | **Made lazy in 1.7.0, wider in 2.0.0** (a shape holds its target and resource as text). Direct-mapped: a collision counts the execute with `operation="other"`, the totals stay right |
| Messages awaiting their ack, consumer tags | 64 × 200 B + 16 × 80 B, mapped at the first RabbitMQ get or consume | **Added in 2.0.0.** A message whose entry is taken before its ack has no handling time; with a prefetch over 64 per thread that happens, and the acks are still counted |
| Fingerprint buffer | 16 KiB + 4 KiB, at the first query, only with `query_fingerprint` | **Kept.** Statements are stored cut at 1,008 B, but the hash covers up to 16 KiB of normalized text so two long statements that differ late get different ids |

## Shared, once per process group

| What | Size | Verdict |
|---|---|---|
| Function slots | `max_functions` × 512 B | **Kept, with an objection.** A slot is 240 B of counters, 24 B of identity and a 192 B name: 456 B, more than 7 cache lines, so 8 lines it is. The 52 spare bytes are what is left of the old reserve for future metrics; dropping them would need a shorter name. Pages of unclaimed slots cost nothing |
| Entrypoint, target and client operation regions | 512 B per slot each | **Kept.** One slot type for every region keeps one claim, flush and scrape path. A region whose collector is off takes no room. A client slot uses the counters a function's memory and sizes would (messages, bytes, misses, redeliveries), so it costs no more than a function's. Its name is mostly unused, but a used shape costs one page share, not a region. An error kind is a slot of its own, claimed only when that failure happens |
| Open connections | 4096 × 16 B, with `connection_lifetime` | **Kept**: the size bounds the table, pages follow use |
| Entrypoint calls in progress, worker lifecycle | 1024 × 24 B each, only when on | **Kept.** The listener scans the in-progress table per entrypoint per scrape (1024 × entrypoints reads; estimate: about a millisecond at 256 entrypoints, not measured) |
| Header: scrape marker, framework, process manager | 8 + 4 + 25 + 25 + 33 B, always | **Added in 2.1.1.** One word the listener writes when a scrape ends (the lingering run waits on it), and three short strings for `php_prometheus_info`; fixed size, no table. Not measured with `bench/memory.sh`: under 100 B on a block of hundreds of KiB |
| Crash records | 16 × 408 B, always | **Added in 2.1.2.** Fixed size, so a crashing process allocates nothing; touched only by a crash. Each thread also maps 64 KiB for the crash handler's stack, untouched until a crash |
| Statement texts | `max_queries` × 1 KiB, only with `query_fingerprint` | **Kept**: never freed while the group lives, by design; bounded by `max_queries`, then `query_id="other"` |

## The listener

| What | Size | Verdict |
|---|---|---|
| Output buffer | 24 KiB per connection, up to 16 connections | **Kept**: fixed, so the listener never allocates; only connections in use touch theirs |
| `seen[]` | 32 B per slot, for gauge expiry and recycling | **Kept** |
| Caller list | 4 B × `max_functions` × 16 connections, reserved, only with `top` and callers | **Kept**: untouched pages are free; not measured yet |
| Scrape time | ~1 ms for an API pod, ~5–7 ms for 3,500 functions in `worker` (31,000 lines) | **Kept.** `rank_top` is N passes over the function table, fine at N = 10 |

## Per call

The costs are in [cost.md](../cost.md). Reviewed in 1.7.0: the work for a
setting that is off is a predictable branch on `pp_cfg`, and the choices
that can be made once (which handler, which copy size) are made at MINIT.
Per-call time did not change in 1.7.0 (within the VM's noise, `bench/run.sh`
and a request-shaped loop).

## Open

- Label values are written as they are, except bytes that aren't valid
  UTF-8 (U+FFFD since 1.7.0). A pathological name, 191 bytes of `\` or
  invalid bytes, can make one histogram step larger than the listener's
  10 KiB unit: the output is cut, not overrun. No real name comes close.
