# Debugging

From a symptom to the code that explains it. What a user should send when
PHP crashes is in [troubleshooting.md](../troubleshooting.md); this page is
what to do with it.

## A crash (SIGSEGV, SIGABRT)

1. **Narrow the hook.** Run with `php_prometheus.function_hook = execute`.
   If the crash goes away, it is in the observer path (`pp_observer_init`,
   the begin/end handlers) or an engine bug around observers; if it stays,
   look at the shadow stack, names or slots. Then turn collectors off one by
   one (`connections`, `queries`, `collect_sizes`, `entrypoint_callers=`)
   until it stops.
2. **Reproduce in a test.** A `.phpt` that crashes before the fix is the
   first commit of the fix. Most crashes so far came from engine behaviour
   that differs between versions (see the [traps](compatibility.md#traps-already-hit)):
   run the reproduction on PHP 7.0, 8.1.2 and the newest 8.x.
3. **Sanitizers.** The CI job builds with ASAN and UBSAN; locally, in the
   PHP 8.4 image:

   ```sh
   make CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" \
        LDFLAGS="-fsanitize=address,undefined"
   ```

   PHP loads extensions with `RTLD_DEEPBIND`, which the sanitizers refuse:
   CI preloads a small `dlopen` wrapper that strips the flag (see the
   `sanitizers` job in `.github/workflows/ci.yml`), and so must you.
4. **gdb.** Release builds keep symbols. Under php-fpm, `pm = static` and
   `pm.max_children = 1` send every request to one worker:
   `gdb -p "$(pgrep -f 'php-fpm: pool' | head -1)" -ex continue`, then `bt`
   at the signal. `p *PPG(frames)@PPG(depth)` shows the shadow stack on NTS
   builds.
5. **A fatal error path.** A fatal error unwinds with a longjmp that skips
   the ends of open calls; `pp_abort_all` ends them as `abort` from the
   error callback. A crash after a fatal error is usually a frame read after
   the engine freed it.

## A wrong number

- **Read the shared block from a test.** Set `flush_interval = 0` so counts
  are visible at once, then `pp_scrape()` mid-request; with flushing on,
  counts reach the block at request end.
- **Counted twice or not at all.** On PHP 8.1 internal functions go through
  `zend_execute_internal`, not the observer: one hook per function type.
  Check that a new code path doesn't count in both. A fork's child drops its
  parent's flush copy (`delta_pid`); a slot recycled during a copy's life
  drops it (`gen`).
- **Self time looks wrong.** `mode = self` subtracts observed children only;
  a child that isn't observed (excluded, outside the app) counts in its
  caller. That is by design ([design 6](../design.md#6-attribution-modes)).
- **A gauge is missing.** It expires after `gauge_expiry` seconds without a
  call; `other` series never have one.

## A missing series

In this order:

1. Is the function observed? `functions = app` skips vendor code and
   built-ins outside `app_categories`; `exclude` skips by name.
2. Did it get a slot? Past `max_functions` (or `max_entrypoints`,
   `max_targets`, `max_queries`), it counts in `name="other"`:
   `php_prometheus_functions_tracked` against `php_prometheus_max_functions`,
   and `php_prometheus_overflow_calls_total`, tell.
3. Is it shown? With `function_metrics = top` only the top N by own time
   and by retained memory get series; `zero_series = 0` hides series that
   are 0.
4. Is the listener up? `GET /healthz`; the startup line appears about 10 s
   after the group starts, on standard error. A port held by another
   process is retried quietly for 30 s, then warned about once.

## The listener

It runs without PHP: no `php_error_docref`, no logs besides the startup
line and a few warnings written with `write(2)`. To watch it, `strace -f -p`
its pid (it names itself `php-prometheus`: `pgrep php-prometheus`). It exits when the last PHP process of its group is gone; one
that stays means a process of the group is still alive (a stuck worker, a
`php -S` in the background).
