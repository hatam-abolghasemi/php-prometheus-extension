# Maintaining php-prometheus-extension

These pages are for the people who change the extension: fixing a bug,
adding a setting or a collector, reviewing a pull request, cutting a release.
The rest of `docs/` explains what the extension does and why
([design](../design.md)); these explain where that lives in the code and what
must stay true when you touch it.

Most of the code was written with an AI assistant, change by change, against
rules set by a human maintainer and checked on real applications. The rules
are written down here so they outlive any one conversation. Where a page
names a file or a function, it is the code at the time of writing; when you
change one, change the page in the same commit.

## Read in this order

1. [Architecture tour](architecture.md): one call's path from the engine to
   `/metrics`, the files that carry it, and the shared memory it lands in.
2. [Rules](rules.md): what every change must keep. Read this before writing
   code.
3. [Changing things](changing.md): checklists for a new setting, collector,
   metric family or test, and for a release.
4. [PHP versions and runtimes](compatibility.md): the build and test matrix,
   and the traps already hit, each with the test that holds it.
5. [Debugging](debugging.md): a crash, a wrong number, a missing series.
6. [Resource ledger](resources.md): every byte and every cost per call, what
   it buys, and the objections written down for what was kept.

[CONTRIBUTING](../../CONTRIBUTING.md) has the mechanics: building, running
the tests, opening a pull request.

## The five-minute version

- A PHP extension in C, one source tree for PHP 7.0 to 7.4 and 8.1 to 8.6.
  No framework, SAPI or process manager is ever named in the code: what
  differs between them is a documented php.ini preset
  ([the one rule](../design.md#1-goal-and-the-one-rule)).
- Every observed call is timed on the hot path (`pp_hooks.c`) and added to a
  **slot** in one shared memory block (`pp_shm.c`), directly or through the
  worker's private copy flushed at request end.
- A **listener** process, forked at startup, serves `GET /metrics` from that
  block (`pp_http.c`, `pp_scrape.c`). It never runs PHP code and uses raw
  syscalls only.
- Everything is a `php_prometheus.*` setting with a default; `type` (`api`,
  `worker`, `cron`) turns on a set of collectors. With `type` unset, nothing
  new turns on.
- A change passes the suite without opcache, with opcache, with the JIT and
  with `function_hook = execute`, under php-fpm, on PHP 7.0 and 8.6. CPU and
  memory stay where they were, measured with `bench/`.
