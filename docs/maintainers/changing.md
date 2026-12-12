# Changing things

Checklists for the changes that come up again and again. Each item is
something that was once forgotten.

## A new setting

1. Register it in `PHP_INI_BEGIN()` in `src/php_prometheus.c`, always
   `PHP_INI_SYSTEM`, with its default as the registered value.
2. Read it once at MINIT with the helper that fits (`ini_bool`, `ini_uint`
   with its range, `parse_seconds`, a glob or category list) into `pp_cfg`.
   An invalid value warns through `bad()` and falls back to the default:
   never parse it by hand, never fail startup.
3. A type turns it on? Add a row to `type_defaults`. Nothing else is needed
   for precedence (php.ini wins), `ini_get()` and the `(type)` marker.
4. Add it to the startup line (`build_startup_line`) if users will want to
   see its value in logs.
5. Document it in [configuration.md](../configuration.md): the main table if
   most users choose it, the Advanced table if it is an internal limit.
6. CHANGELOG, under Added, with its default.
7. A test, and a case in `018-invalid-ini` or `034-invalid-ini-more` for its
   invalid values.

## A new collector

The checklist every 1.x collector followed.

1. **Setting**: as above; off with `type` unset, on through the types it
   suits.
2. **Where it counts**: a slot kind (`PP_KIND_*` in `pp.h`, kind is 16 bits,
   256 and up are free) and the name it gives its slots, or a table of its
   own in the shared block. A table is sized in `pp_shm_create` and takes
   no room when the collector is off.
3. **Per-thread state**: allocated at its first use (`pp_lazy_alloc` for
   anything large), freed in `pp_thread_free`; never on the hot path.
4. **Flag**: a `PP_F_*` bit in `pp_hdr->flags` when the listener needs to
   know it is on.
5. **Family**: written in `pp_scrape.c` as a step of `pp_scrape_step`, with
   a `# HELP` line that says exactly what is counted, its unit and its
   labels. Bounded labels and an `other` series past the limit.
6. **Layout**: if the shared layout changed, bump `PP_SHM_VERSION`.
7. **Docs**: [configuration.md](../configuration.md),
   [metrics.md](../metrics.md) (family, labels, series count),
   [workloads.md](../workloads.md) for the types that turn it on, the cost
   in [cost.md](../cost.md), and the section of [design.md](../design.md)
   that explains how it works.
8. **Grafana**: a panel in `grafana/php-dashboard.json` if it answers a
   question someone will ask; high-cardinality panels in a collapsed row.
9. **Tests**: on and off, the limit and `other`, a fork or a second worker
   if it shares state, PHP 7.0 syntax.
10. **Measured**: `bench/run.sh` for anything on the hot path,
    `bench/memory.sh` for anything that allocates; the
    [resource ledger](resources.md) gets its entry.

## A new client, or a client's new operation

1. **Kind**: a `PP_QK_*` in `pp_client.h`, in its client's range (SQL before
   `PP_QK_REDIS`, Redis before `PP_QK_AMQP_PUBLISH`, queues after: the
   engine dispatches by range), and its name in the client's table, with
   whether it is an internal or a user function.
2. **A new client**: a `PP_CT_*` (after `PP_CT_RDKAFKA`, before
   `PP_CT_END`), its name in `client_names` (`pp_client.c`) and
   `type_names` (`pp_conn.c`), and in the lists of the `clients` warnings
   (`php_prometheus.c`) and of [clients](../clients.md). `PP_SHM_VERSION`
   goes up: the target "other" slots are per type.
3. **Begin** reads the arguments into the `pp_op` (a user function's frame
   is gone by its end on the execute backend); **end** reads only the
   result and `op->obj`/`op->obj2`, which the engine checks are alive (and
   holds `obj2` for the call). Set `PP_OPF_SKIP` for a call that is not an
   operation (a prepare, a constructor), `PP_OPF_UNTIMED` for one that
   blocks for as long as it consumes.
4. **Properties**: `pp_prop`/`pp_prop2`, never `zend_read_property` on a
   user class (it can run `__get`); both spellings when the library renamed
   one between versions. A method of an extension's object only through
   `pp_call_method`, on a rare path.
5. **Errors**: a kind from `pp_error_kind`, or the client's own (SQLSTATE,
   a Kafka code), from the bounded list in [clients](../clients.md#errors);
   a new name goes into that list and the `php_client_errors_total` help line.
6. **Tests**: a stand-in under `tests/fixtures/vendor/clients/` for a
   library (no server needed); a test against a real server for an
   extension, skipped without one (`PP_*_HOST`), and run against one before
   a release; both function hooks.

## A new metric in an existing family

1. Counters in `PP_COUNT_FIELDS` (before `buckets`) if a call adds to them,
   so the flush copy carries them; `pp_flush` adds them.
2. The family's help line, [metrics.md](../metrics.md) and the series
   count.
3. A test asserting the value, not only that the series exists.

## A new test

- `tests/NNN-name.phpt`, the next free number. Add it to `package.xml`.
- A listener port no other test uses: `grep -h "listen=" tests/*.phpt`.
  `run-tests` runs 4 tests at once.
- PHP 7.0 syntax: no arrow functions, typed properties, nullable types or
  `[]` destructuring. Use the helpers in `tests/pp.inc` (`pp_scrape`,
  `pp_value`, `pp_ep`, ...) instead of new parsing.
- Avoid wall-clock thresholds that a loaded CI machine can miss; assert
  counts, and durations only with a wide margin.
- Tests against a server skip without one: `PP_REDIS_PORT`,
  `PP_AMQP_HOST`, `PP_KAFKA_BROKERS`, `PP_MYSQL_HOST` and `PP_PGSQL_HOST`
  (root / pw and postgres / pw). Before a release, run them against real
  servers: `tests/integration/clients.sh` starts them in Docker.
- It must pass without opcache, with opcache, with the JIT and with
  `function_hook = execute`:

  ```bash
  D=$(php-config --extension-dir)
  for mode in "" "-d zend_extension=$D/opcache.so -d opcache.enable_cli=1" \
      "-d zend_extension=$D/opcache.so -d opcache.enable_cli=1 -d opcache.jit=tracing -d opcache.jit_buffer_size=64M" \
      "-d php_prometheus.function_hook=execute"; do
    NO_INTERACTION=1 TEST_PHP_ARGS="$mode" make test TESTS="-q -j4"
  done
  ```

## Code and comments

- A comment says why, not what. No history ("since 1.2.0", "the draft
  said"): the CHANGELOG has it.
- Each source file includes the system headers it calls into itself.
- `-Wall -Wextra -Werror` must stay clean on every PHP of the matrix.
- New source files go into `config.m4` and `package.xml`.

## A release

1. CHANGELOG: a `## X.Y.Z` section, a one-paragraph summary, then Added,
   Changed, Fixed.
2. `PHP_PROMETHEUS_VERSION` in `src/php_prometheus.h` and both versions in
   `package.xml`; `design.md`'s status line.
3. Commit with the subject `chore(release): X.Y.Z`, last, after the
   commits it releases. Conventional subjects, one line each, no bodies.
4. Push `main`, wait for CI to pass.
5. Tag: `git tag -s vX.Y.Z -m "what it brings"`, push the tag. The release
   workflow checks that tag, source, `package.xml` and CHANGELOG agree,
   builds and tests a `.so` for every PHP minor × NTS/ZTS × glibc/musl ×
   amd64/arm64, and publishes the release with the CHANGELOG section as its
   notes.

A failed release workflow for an existing tag is rerun from Actions →
Release → Run workflow, never by moving the tag.
