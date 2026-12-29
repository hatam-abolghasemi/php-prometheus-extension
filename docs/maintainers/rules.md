# Rules

What every change must keep. Each rule says why it exists and how to check a
change against it. A pull request that breaks one needs a very good reason,
written in its description.

## 1. PHP comes first

Whatever happens to the extension, the application keeps working.

- An invalid setting logs one startup warning naming it, and its default is
  used. PHP startup never fails because of this extension.
- No exception, warning or notice reaches the application from the hot path.
  Errors in the extension's own work (a full table, a failed allocation, a
  missing listener) are counted or dropped, never raised.
  One exception: with the execute hook on PHP before 8.3, a recursion about to
  use up the C stack gets PHP's fatal error, since the alternative is a crash.
- The application's own values are never changed: not
  `memory_get_peak_usage()`, not error handlers, not output.
- The extension never depends on the application's settings, such as a
  framework's debug mode. A crash that only one mode triggers is fixed in the
  extension.

**Check:** `018-invalid-ini` and `034-invalid-ini-more` for settings; a test
that reproduces any crash before it is fixed.

## 2. The one rule: no framework in the code

No code path knows which framework, SAPI or process manager is running.
What differs between them is a php.ini value: `entrypoint_callers`,
`entrypoint_passthrough`, `entrypoints`, `categories`. A preset for a
framework is documentation, not code ([design 1](../design.md#1-goal-and-the-one-rule)).

Two places choose a hook, never what is measured, by what is loaded: PHP
8.1.0 to 8.1.2 (an engine bug) and Swoole without `enable_fiber_mock`
(`function_hook = auto`, in `php_prometheus.c`). A third only reports:
`pp_detect.c` names the SAPI's process manager and the framework whose main
class is already loaded, for the labels of `php_prometheus_info`. It never
autoloads, and its result changes nothing that is measured. Nothing else may.

Client libraries are not frameworks: Predis and php-amqplib are named in
their client's file (`pp_redis.c`, `pp_queue.c`), each a value of
`php_prometheus.clients` that can be turned off
([decision 0002](../decisions/0002-client-libraries.md)). A new one follows
the same pattern: its public methods by name, its properties read with
`pp_prop`, none of its code run.

**Check:** `grep -i` the sources for framework and server names: only those
two checks, the table of `pp_detect.c`, the client libraries' classes in
their client's file, and comments explaining an engine behaviour may name one.

## 3. The hot path stays small

Every observed call runs `pp_begin` and `pp_end_fn`. There:

- nothing is allocated, no lock is taken, no syscall is made besides the
  vDSO clock reads (`collect_cpu` reads the thread CPU clock, a real
  syscall, only for functions averaging `cpu_min_duration`);
- a setting that is off costs a predictable branch, or nothing: decide what
  can be decided at MINIT (which handler to register, which copy size to
  use) once;
- work that can move to a cache miss, to request end or to the listener
  goes there.

**Check:** `bench/run.sh` before and after, on the same machine, in the
same session; the numbers go in the pull request.

## 4. Pay as you go

Every byte held and every cycle spent needs a reason that names the use it
serves. Memory for a collector that is off is not allocated; memory for one
that is on is allocated at its first use and sized by what is used, not by
the worst case. Holding something in reserve is the hardest thing to
justify, and is done only when the trade-off is measured. A gain that is
tiny next to the code it costs is left out, with the reason written down in
the [resource ledger](resources.md); a gain that isn't tiny is not
over-engineering.

**Check:** `bench/memory.sh` before and after for anything that allocates;
the ledger gets the new entry, with its reason.

## 5. Bounded cardinality

A label never takes unbounded values. Every family has a limit (a slot
table, `function_series`, `max_*`) and an `other` series that keeps totals
exact past it. A new label states, in the docs, how many values it can take
and what bounds it.

**Check:** the series count in [metrics.md](../metrics.md#cardinality)
for the new family; a test that fills the table (`011-overflow`,
`039-entrypoint-overflow`).

## 6. The listener never runs PHP

The listener is a forked child that may come from a multi-threaded process:
raw syscalls only, no `malloc`, no stdio, no Zend API. It reads the shared
block and writes to it only to recycle idle slots and to note when a scrape
ended (`last_scrape_ns`).

**Check:** no new `#include` of a Zend header in `pp_http.c` or
`pp_scrape.c`; ASAN and the ZTS (FrankenPHP) jobs in CI.

## 7. Every setting keeps working

Every behaviour is a `php_prometheus.*` setting with a default. No setting
is removed: one nobody needs moves to the Advanced table of
[configuration.md](../configuration.md#advanced-settings), and keeps being
read. With `type` unset, a new collector stays off; a type turns it on
through the `type_defaults` table.

Within 1.x, [stability.md](../stability.md) holds: no metric, label or
setting is renamed or removed, and no default changes.

**Check:** the setting is in `docs/configuration.md` and the CHANGELOG; the
startup line shows it.

## 8. Every metric means exactly what its help line says

A value that can't be measured is left out, not guessed: no zero for
"unknown", no average where only a last value exists. A counter only goes
up while the process group lives.

**Check:** the help line, [metrics.md](../metrics.md) and the test that
asserts the value agree.

## 9. Measured, then written down

Numbers in the docs are measured, with the tool named (`bench/...`), or
marked as estimates. A claim about cost that isn't measured says so.

## 10. Public and neutral

The repository is a public open-source project: no company, host, cluster
or internal name in code, tests, docs or commit messages.
