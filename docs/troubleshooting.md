# Troubleshooting and limits

What to send when PHP crashes, and the limits worth knowing.

## If PHP crashes

A worker that dies on a signal (`exited on signal 11 (SIGSEGV)` in php-fpm's
log, a 502 from nginx) is a bug to report. What helps most, in this order:

1. The extension's own line, `php_prometheus X.Y.Z: error: PHP process N
   crashed` ([Settings](configuration.md#settings)): the signal, the innermost
   observed call and the entrypoint. It is written for every crash, so it
   doesn't say the extension caused it: compare with `php_prometheus.enable = 0`.
2. The startup line ([Settings](configuration.md#settings)): the version, PHP
   and the effective settings.
3. Whether it follows the application's mode: the same image with the
   framework's debug mode on and off (`APP_DEBUG`), with a cache warmed at
   build time and without, with a higher `memory_limit`.
4. A backtrace. Release `.so` files keep their symbols, so a backtrace names
   functions and lines. In a container, `core_pattern` is a host setting, and
   a pipe to a host handler (systemd-coredump, apport) keeps the core from the
   pod. Attaching gdb to a worker in a copy of the pod is often simpler
   (the container needs the `SYS_PTRACE` capability). With `pm = static` and
   `pm.max_children = 1`, every request reaches that one worker:

   ```sh
   apt-get install -y gdb
   gdb -p "$(pgrep -f 'php-fpm: pool' | head -1)" -ex continue
   # send one request that crashes; at the SIGSEGV, in gdb:
   bt
   ```

5. `php_prometheus.function_hook = execute` as a test: if the crash goes away,
   it is in the Observer API path.

Turning debug mode off is a workaround, never the fix: the extension must not
depend on how the application runs.

## Limits worth knowing

- Calls through `__call` and `__callStatic` are seen only as the magic
  method; the engine doesn't report the trampoline.
- On PHP 7, and with `function_hook = execute`, each PHP call also uses the
  process's C stack: a recursion over about 30,000 calls deep (with the usual
  8 MB `ulimit -s`) ends with the fatal error `Maximum call stack size
  reached`, where PHP alone would go on to its `memory_limit`. PHP 8.3 and
  later check this themselves (`zend.max_allowed_stack_size`).
- A file's top-level code and `eval()`'d code are not functions and are not
  observed; `php_autoload_seconds_total` covers class loading.
- Durations are wall time; a call suspended in a fiber or coroutine keeps its
  clock running.
- Each generator resume is one observation.
- Counters start at 0 when the process group starts (a php-fpm reload or
  restart); `rate()` handles that.
- A function whose slot was recycled (idle for `slot_idle_expiry` while the
  table was nearly full) loses its series; if it runs again, its counters
  start at 0 in a new slot. Category totals keep its counts.
- Opcache removes calls to trivial functions at compile time; those calls
  never happen, so they are not counted.
- With `functions = app`, a function excluded by path is not observed even
  when it calls your code back: your callback is observed, the library
  function around it is not.
- With `sample_rate` above 1, the average is `duration_seconds_total` divided
  by `calls_total / sample_rate`.
- A long-running worker's counts reach a scrape up to one second late, and
  an idle one's last counts wait for its next call (`flush_interval`, `0`
  turns that off).
