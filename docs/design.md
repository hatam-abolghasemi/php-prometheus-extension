# php-prometheus-extension: design

Status: describes 1.2.0. Target: PHP 7.0 to 7.4 and 8.1 to 8.6 (not 8.0), NTS and ZTS,
Linux x86_64 and aarch64.

This document describes how the extension works, why it is built that way, and
what it does and does not promise. Every engine interaction named here was
checked against the php-src branches PHP-8.1 to PHP-8.4 (PHP 7's backend: 3.6),
and CI runs the test suite on every supported minor, 7.0 to 7.4 and 8.1 to
8.6, NTS and ZTS; where a claim is not verified, it says so.

## 1. Goal and the one rule

Load one `.so` from php.ini and get function-level and runtime metrics in
Prometheus text format at `GET /metrics`. No application, framework or server
change.

**The rule: no code path knows which framework, SAPI or process manager is
running.** The extension uses only things every PHP process has: module
startup and shutdown, the engine's Observer API, fork and threads as the OS
provides them. php-fpm, Apache prefork and worker, CLI, Swoole, RoadRunner and
FrankenPHP must all work because of how the pieces are built, not because of
special cases. Where a runtime behaves differently (for example, a worker that
never ends its "request"), the design is chosen so the metric stays true
anyway, or the metric is left out.

One exception, about choosing a hook and never about what is measured: since
1.1.0 `function_hook = auto` picks `execute` when the `swoole` extension is
loaded without `swoole.enable_fiber_mock`, because the Observer API then
loses calls and can crash (3.2). It sits next to the PHP 8.1.0 to 8.1.2 check
(3.7), which names an engine bug the same way.

Consequence for scope: the request-lifecycle metrics from the original catalogue
(`php_requests_total`, `php_request_duration_seconds`,
`php_memory_peak_bytes` per request) are **left out**. In worker-mode runtimes a
"request" in the engine's sense lasts as long as the worker, so these metrics
would lie there. Request handling time is still visible generically: the
framework's handler is a function (for example `HttpKernel::handle`) and shows
up like any other function in `inclusive` mode with `functions = all`.

**What is observed by default: the application's own code.** Up to 0.0.4
every function was observed. In a framework application that is mostly the
framework and small built-ins (`str_starts_with`, `dirname`,
`Composer\Autoload\ClassLoader::findFile`), called tens of thousands of times
for a few hundred nanoseconds each: most of the series and most of the
overhead, for numbers nobody reads. Since 0.0.5, `functions = app` observes
functions defined outside `exclude_paths` (default `*/vendor/*,*/var/cache/*`) and built-ins
with a category; see 3.3. This keeps the rule: the default path pattern is
Composer's, not a framework's, and categories match PHP extension APIs only.

## 2. Architecture

```
                    php.ini: extension=php_prometheus.so
                                   |
              MINIT (once, in the first PHP process)
              |  1. mmap(MAP_SHARED|MAP_ANONYMOUS)  -> shared block
              |  2. pipe(O_CLOEXEC on write end)    -> liveness pipe
              |  3. fork()                          -> listener process
              |  4. register observer, error, gc, autoload hooks
              v
   +---------------------------- process group ---------------------------+
   |                                                                      |
   |  PHP process / thread (any SAPI)        listener process             |
   |  +---------------------------+          +--------------------------+ |
   |  | observer begin/end hooks  |          | poll() loop, raw syscalls| |
   |  | per-thread shadow stack   |          | GET /metrics, /healthz   | |
   |  | process-local name cache  |          | reads shared block only  | |
   |  +-------------+-------------+          +-------------+------------+ |
   |                | atomic adds                          | plain loads  |
   |                v                                      v              |
   |        +-----------------------------------------------------+      |
   |        | shared block: header | categories | pids | slots    |      |
   |        +-----------------------------------------------------+      |
   |  forked workers inherit the mapping and the pipe write end           |
   +----------------------------------------------------------------------+
                                   ^
                                   | HTTP (0.0.0.0 by default)
                               Prometheus
```

Why this shape works everywhere:

| Runtime | Where MINIT runs | How workers see the shared block |
|---|---|---|
| php-fpm | master, before forking pools | inherited by fork |
| Apache prefork | parent, before forking children | inherited by fork |
| Apache worker / event (ZTS) | parent | fork + threads in each child |
| Swoole | the CLI process that starts the server | manager and workers are forked descendants |
| RoadRunner | each PHP worker is its own CLI process | each worker has its own group (see 7.4) |
| FrankenPHP (ZTS) | inside the Go process | threads of the same process |
| CLI script / queue consumer | the script's process | itself, plus any `pcntl_fork` children |

A thread shares the mapping by being in the same process; a forked child
shares it because `MAP_SHARED` mappings survive fork. No code checks which case
applies.

`php_prometheus_workers` counts the processes in a pid table in the shared
block. A process adds itself at its first call: a private page marked
`MADV_WIPEONFORK` (Linux 4.14) reads 0 in every forked child, so the check is
one load per call. The flag is defined by hand when old C library headers
lack it. Where the kernel refuses it, a process compares its pid at each
request start and every 65536 calls instead.

## 3. Hooks into the engine

### 3.1 Function calls

| PHP, backend | User functions | Internal functions |
|---|---|---|
| 7.0 to 7.4, `execute` | `zend_execute_ex` wrapper | `zend_execute_internal` wrapper |
| 8.1, `observer` | Observer API (`zend_observer_fcall_register`) | `zend_execute_internal` wrapper |
| 8.2+, `observer` | Observer API | Observer API |
| 8.x, `execute` | `zend_execute_ex` wrapper | `zend_execute_internal` wrapper |

The backend is chosen once, at MINIT, by `php_prometheus.function_hook`
(`auto`, `observer`, `execute`). `auto` takes `observer` on 8.x, except on
8.1.0 to 8.1.2 (3.7), and `execute` on 7.x, the only backend 7.x builds have.
The decision reads the running engine's `PHP_VERSION_ID` constant, not the
headers the `.so` was built with: one 8.1 build serves 8.1.0 to 8.1.x, and
constants are registered before any extension's MINIT.

8.0 is not supported: the extension has never been built or tested against
its Observer API, and 8.0 is out of support. PHP 7 is supported through a
separate backend chosen at compile time (7.4 since 0.1.0, 7.0 to 7.3 since
0.2.0); see 3.6.

Verified in php-src: in 8.1 the observer asserts `function->type !=
ZEND_INTERNAL_FUNCTION` and never installs on internal functions; from 8.2 the
VM's `ZEND_DO_ICALL` and `zend_call_function()` call `ZEND_OBSERVER_FCALL_BEGIN/END`
for internal functions too. So on 8.1 the extension chains `zend_execute_internal`
(saves the previous pointer and calls it, so it stacks with any other
extension); on 8.2+ it never touches that pointer. The choice is made at compile
time from `PHP_VERSION_ID`, so one function is never seen by two hooks and
nothing is counted twice.

With the `observer` backend the extension does **not** override `zend_execute_ex`. That keeps the JIT
working and removes every load-order requirement with Xdebug, Tideways, New
Relic, Datadog and others: observers from several extensions run side by side
by design. The pointers it does chain (`zend_execute_internal` on 8.1,
`gc_collect_cycles`, `zend_autoload`) are saved at MINIT and called through, so
load order only changes which wrapper runs first, never correctness. At
MSHUTDOWN a pointer is restored only if it still points to our wrapper.

Observer facts the design depends on (all verified):

- Handlers are installed per function lazily, and the install state lives in
  the run-time cache, which the engine clears at every request start
  (`zend_activate` zeroes the map_ptr area and re-inits the internal run-time
  cache). So the observer's init callback runs **once per function per
  request**. Name resolution must therefore not happen there; see 3.3.
- Returning no handlers from the init callback makes a function unobserved
  for that request at zero further cost. Excluded functions use this.
- Calls through `__call`/`__callStatic` trampolines are not observable
  (`ZEND_OBSERVABLE_FN` excludes `ZEND_ACC_CALL_VIA_TRAMPOLINE`). The magic
  method itself is observed when it runs as a real method.
- Generators: each resume fires begin (`zend_observer_generator_resume`) and
  each yield fires end. A generator shows one "call" per resume segment, with
  that segment's duration. Documented as such.
- After a bailout (fatal error, timeout), `php_request_shutdown` calls
  `zend_observer_fcall_end_all()`, which runs end handlers for every frame
  still open, with no return value. On 8.1 this skips internal frames; those
  are cleaned by the shadow-stack reset in 3.2.

### 3.2 The shadow stack, and why it is coroutine-safe without knowing about coroutines

Each thread keeps a fixed array (allocated at thread startup, never on the hot
path) of entries:

```
struct pp_frame { const zend_execute_data *ex; uint64_t start_ns, child_ns, cpu0, child_cpu;
                 size_t mem0, mem_max; uint64_t in_bytes; int32_t parent; uint32_t flags; }  // 64 bytes
```

- **begin**: push `{ex, now}`. To find the caller, walk `ex->prev_execute_data`
  to the nearest frame that has an entry; in practice it is the entry right
  below.
- **end**: find the entry whose `ex` matches, searching down from the top
  (almost always the top itself). Compute the duration, add it to the parent
  entry's `child_ns`, set the parent's `had_child` flag, remove the entry. An
  entry removed from the middle is marked dead and dropped when it reaches the
  top.

Why matching on the frame pointer matters: Fibers, Swoole coroutines, AMPHP and
ReactPHP all interleave frames from different call chains on one thread. A
plain push/pop stack corrupts there. Matching by `execute_data` pointer, and
finding the parent through the frame's own `prev_execute_data` chain (which
always belongs to the same coroutine), keeps each call chain correct no matter
how the runtime switches between them. No Fiber hook and no Swoole-specific code
is needed.

Verified under Swoole 6.3.0 (`tests/integration/swoole.sh`), with one
condition that is the engine's, not this extension's: the Observer API keeps
its own chain of open observed frames (`current_observed_frame`), and swaps it
only when a runtime reports a stack switch through
`zend_observer_fiber_switch_notify()`. Fibers always do. Swoole does only with
`swoole.enable_fiber_mock = On` (default Off; Swoole's own tracer turns it
on). Without it, the engine skips end handlers whose frame isn't the head of
its chain, so calls go uncounted, and at request end
`zend_observer_fcall_end_all()` walks frames of finished coroutines and
crashes. Every Observer-API extension hits this (OpenTelemetry, Datadog,
this one). With the setting on, all three modes are exact under interleaved
coroutines.

Bounds: 512 entries per thread by default (64 bytes each, 32 KiB). The whole
stack is searched for a frame's caller, because with interleaved coroutines the
caller can sit below other coroutines' frames; normally it is the top entry, so
the common case is one comparison. Deeper calls are counted but
not timed (`php_prometheus_untimed_calls_total`). Entries of a coroutine that is
abandoned without unwinding stay until request shutdown, where the stack is
reset. In worker runtimes that is rare; the untimed counter makes it visible if
it happens.

Wall time: a frame suspended in a coroutine keeps its clock running. Durations
are wall time, which is what "how long did this call take" means.

A fiber's frames belong to the fiber's own chain, whose root's caller is
`Fiber::start`. So in `self` mode, time a fiber runs inside a later
`Fiber::resume()` stays in `Fiber::resume`'s self time; the fiber's own
functions still get their own times right (tested in `tests/019-fibers.phpt`).

### 3.3 Names, resolved once and cached

The metric label is the function's display name, built from engine data only:

| Kind | Label | Source |
|---|---|---|
| function | `json_decode`, `App\foo` | `func->common.function_name` |
| method | `Class::method` | `func->common.scope->name` + `::` + name |
| closure | `{closure}@<file>:<line>` | `op_array.filename`, `op_array.line_start` |
| anonymous class method | `class@anonymous@<file>:<line>::method` | text after the NUL in the class name, with the `$<hex>` suffix removed |

Notes:
- Closures use the same format on every version. PHP 8.4 changed the engine's
  own closure names to `{closure:Class::method():12}` (verified in
  `zend_compile.c`); 8.1 to 8.3 use plain `{closure}`. Building our own format
  keeps one name per concept across PHP upgrades.
- Long file paths are cut from the left (`...rc/Controller/Foo.php:42`), so the
  most specific part stays. Names are at most 191 bytes.
- Methods are named by `scope`, the class that declares the method. An
  inherited method keeps its parent's name (bounded). A trait method is
  copied into each class that uses it, with that class as its scope, so a
  trait used by 50 classes gives 50 names. That is honest about where the code
  runs; if it turns out to cost too many series, a `trait` naming option can
  come later without a layout change.

Filtering, also decided on a cache miss: a function is **excluded** (not
observed at all, the same as `exclude`) when it matches `exclude`, or when
`functions = app` and it is outside what is observed by default: a built-in
whose category isn't in `app_categories` (default `db,cache,http,net,fs,proc,sleep`:
where code waits; `regex`, `json`, `serialize`, `crypto` and `compress` only
compute, and `preg_match` alone is often the most called function in a
framework application, at about a microsecond a call), a user function whose
`op_array.filename` matches `exclude_paths`, or, unless `app_constructors`
is on, a user-defined `__construct`: called once per object, usually a few
assignments, and its time stays in the caller. Built-in constructors are not
affected, so `PDO::__construct`, the database connect, stays observed. A
name pattern can't tell the two apart, which is why this is not an entry in
the default `exclude` list. A match in `include` or in a user `categories` rule overrides
the second case, so one library can be brought back by name. Closures are
judged by the file they are defined in: an application closure passed to a
library is observed, a library's own closure is not. Excluded user functions
cost nothing from the next request's observer init on (none is installed);
on PHP 8.1 an excluded built-in still goes through the `zend_execute_internal`
wrapper, which answers from the cache (measured: about 11 ns per call, against
about 7 ns on 8.3 for the engine's own observer check that every call pays
once any observer is registered).

Adaptive skipping (stop observing a function once its average stays under a
threshold) was considered and left out: in `leaf` and `self` mode a skipped
function's time moves to its caller, so series would change meaning partway
through a run, differently after every restart, and in worker-mode runtimes
the observer's init runs once per worker, so a later decision can't uninstall
the handlers. A static rule gives the same saving for the functions that
matter, and the same answer every time.

Caching: a process-local open-addressing table maps a function identity to its
slot (or to "excluded"). The identity is built from hashes the engine already
keeps: `ZSTR_H` of the function name and the scope's name (interned strings
under opcache, hash already computed), plus `filename` and `line_start` for
closures. A hit compares the zend_string pointers first and the contents only
if the pointers differ. The cache lives in the process, not in a function or
op_array, because opcache op_arrays sit in read-only shared memory and the
run-time cache is wiped every request. The glob filters, category rules and the
shared-memory slot lookup run only on a cache miss, normally once per function
per process lifetime.

### 3.4 Outcome: ok, exception, abort

The spec asked for `status=ok|exception`. That cannot be true for `exit()`,
fatal errors and timeouts, so this design adds a third, bounded value, which
is a change from the spec:

| Case | How it is detected (verified) | status |
|---|---|---|
| normal return | end handler, `EG(exception) == NULL` | `ok` |
| thrown exception | `EG(exception) != NULL` and not an unwind exit | `exception` |
| `exit()` / `die()` | PHP 8 unwinds `exit` as an internal exception: `zend_is_unwind_exit(EG(exception))` | `abort` |
| fatal error, timeout | the error observer sees `E_ERROR`-class errors before the bailout and sets a per-thread flag; `zend_observer_fcall_end_all()` then ends the open frames | `abort` |
| `SIGKILL`, OOM kill, segfault | nothing runs | not recorded |

Exception unwinding runs every end handler with the exception set, so nested
frames are all recorded as `exception` up to the frame that catches it.

### 3.5 Runtime hooks

| Metric | Hook | Versions |
|---|---|---|
| `php_errors_total{level}` | `zend_observer_error_register` | 8.0+, verified |
| `php_gc_runs_total`, `php_gc_collected_total` | wrap the `gc_collect_cycles` function pointer; automatic collection calls it too (`gc_adjust_threshold(gc_collect_cycles())`) | 8.1+, verified |
| `php_autoload_calls_total`, `php_autoload_seconds_total` | wrap the `zend_autoload` pointer that SPL sets in its MINIT; the module declares `ZEND_MOD_REQUIRED("spl")` so our MINIT runs after SPL's | 8.1+, verified |

Error counting: the error observer is notified before `error_reporting`, `@`
and user error handlers are applied (verified in `zend_error_impl`). So
`php_errors_total` counts errors **raised**, including suppressed ones and ones
a framework turns into exceptions. The help text says exactly that. `level`
takes one of the 15 `E_*` names in lowercase (`warning`, `deprecated`,
`user_notice`...).

### 3.6 PHP 7

PHP 7 has no Observer API. Since 0.1.0 (7.4) and 0.2.0 (7.0 to 7.3) the
extension supports it through a second backend, the `execute` backend. Since
0.2.4, 8.x builds contain it too, for 8.1.0 to 8.1.2 (3.7) and for anyone who
sets `function_hook = execute`. On 8.x it differs in three places: `exit()`
is an exception there and unwinds through the wrappers, so no `ZEND_EXIT`
handler; the error callback is the 8.x `zend_error_cb` signature, wrapped only
to end open calls (errors are still counted by the error observer, which runs
first); and opcache's JIT turns itself off when `zend_execute_ex` is
replaced.

- **User functions** go through a `zend_execute_ex` wrapper: with the pointer
  replaced, the compiler emits `ZEND_DO_FCALL`, which calls through it, instead
  of `ZEND_DO_UCALL`. The wrapper resolves the function in the process cache
  on every call (there is no per-request install to skip unobserved ones),
  calls `pp_begin`, the previous `zend_execute_ex`, and `pp_end`. The frame is
  freed when the call returns, so the shadow stack keeps the function from
  begin, and the return value pointer is read before the call: the caller's
  slot, NULL when the result is unused. A generator's frame holds the
  Generator object in that field, not a zval, so a resume never reads it
  (before 0.2.4 it did, and the value's type came from the object's handle
  number: a crash once enough Generators were alive).
- **Generators**: from 7.1 the generator function's own call only creates
  the Generator; its frame has no `ZEND_CALL_GENERATOR` flag and is not
  observed. 7.0 creates it without entering the function. Each resume is
  observed, as on 8.x.
- **Differences between 7.x minors**, all at compile time: 7.0 to 7.2 have no
  `zend_gc_get_status` (the GC run counter is read from `GC_G(gc_runs)`), 7.0
  and 7.1 no `ZEND_ACC_FAKE_CLOSURE` and no `zif_handler` type, and 7.0 to 7.3
  name anonymous classes after a memory address that differs between
  processes, so their display name is built from the class's file and start
  line instead, the same text 7.4 and 8.x produce.
- **Internal functions** use the same `zend_execute_internal` wrapper as 8.1.
- **Abort**: a fatal error or `exit()` unwinds with a longjmp, past the
  wrappers' ends. The error callback (a `zend_error_cb` wrapper) and a user
  opcode handler on `ZEND_EXIT` end every open call as `abort` first
  (`pp_abort_all`), the job `zend_observer_fcall_end_all` does on 8.x.
- **Runtime counters**: errors through the `zend_error_cb` wrapper, which only
  sees errors that a user error handler didn't take; autoloading by wrapping
  the handler of `spl_autoload_call`, the function `spl_autoload_register`
  makes the engine's autoloader; garbage collection through the same
  `gc_collect_cycles` pointer as 8.x.

Cost, measured: about 106 ns per observed call at the defaults (115 ns on
8.3 on the same machine), and 4 to 6 ns for a call that isn't observed.

### 3.7 PHP 8.1.0 to 8.1.2: attribute instantiation

`ReflectionAttribute::newInstance()` calls the attribute's constructor
through a dummy call frame. On 8.1.0 to 8.1.2 that frame and its function
live on the C stack, zeroed, with no run-time cache (php-src #81430, fixed in
8.1.3 by allocating them on the VM stack). When an observed function ends and
it was not the first observed frame, `zend_observer_fcall_end` walks the
previous frames to find the last observed one, and reads the observer data of
the dummy function: a NULL dereference. After a bailout,
`zend_observer_fcall_end_all` walks the same chain with the stack already
unwound. Any extension with an observer triggers it: the attribute's
constructor needs to be observed, or to call something observed, while
another observed call is open below.

Frameworks instantiate attributes while building their container (Symfony's
autoconfiguration, Laravel's attribute-based registration). With the
container compiled at runtime, as in debug mode without a warmed cache, the
first request of every worker crashed; with a warmed production cache the
same code never runs during a request. That is why the extension, not the
application's mode, has to change: `function_hook = auto` takes the `execute`
backend on these three releases, and the Observer API is never registered
there. The check is by version: distribution packages with the fix
backported (Ubuntu 22.04's `8.1.2-1ubuntu2.15` and later) still report 8.1.2,
and can set `observer` explicitly.

Verified: a Symfony 6.4 application in debug mode under php-fpm on 8.1.2
crashed every worker with the observer and none with `execute`; on 8.1.31
neither crashed. Tests: `031-attribute-instantiation`, `032-attribute-bailout`
and the php-fpm bailout case, with an 8.1.2 job in CI.

### 3.8 Entrypoints

Function metrics answer "which code is slow"; an entrypoint answers "which
endpoint", as the application sees it: the controller of a request, measured
inclusively. Detection is a setting, never framework code (the one rule):
`entrypoint_callers` names the dispatchers, and a function is an entrypoint
when its caller is one of them and calls it through a callable.

**Finding the caller.** From the called frame up `prev_execute_data`:
internal frames are skipped (`call_user_func_array` sits between Symfony
3.4's kernel and its controller), and so are frames matching
`entrypoint_passthrough` (Laravel's `callAction`, including an application's
override). The first remaining user frame is the caller; a file's top-level
code ends the walk. "Is a dispatcher" and "is a passthrough" are flags of the
function's name-cache entry (3.3), computed with its name, so the walk costs
one cache lookup per frame. The called function must not be a passthrough or
a generator itself.

**Through a callable.** The draft rule, "called by a dispatcher", is not
enough: Symfony's `HttpKernel::handleRaw` also calls `filterResponse()`,
constructs `ControllerEvent` and friends, and calls the event dispatcher, and
with only that rule each of them was an entrypoint (seen on a Symfony 6.4
application). What sets the controller apart is the call site: the dispatcher
calls a callable it resolved at runtime. While a call is being made, the
caller frame's `opline` is the `DO_*CALL` opcode; walking back to the `INIT`
opcode that opened it (counting nested calls in the arguments) tells how the
target was named: `INIT_DYNAMIC_CALL` (`$controller(...$args)`, Symfony 4.4+,
Laravel's closure routes), `INIT_USER_CALL` (`call_user_func`), and
`INIT_METHOD_CALL` or `INIT_STATIC_METHOD_CALL` with a non-constant name
(`$controller->{$method}()`, Laravel 11+ without `callAction`) are dynamic;
`INIT_FCALL*`, constant method names and `NEW` are not. A call through a
skipped internal frame or passthrough counts as through a callable. If the
caller's `opline` is not a call opcode at all, the function was entered from
the middle of an opcode (autoloading during `new`, a destructor, an error
handler) and is not an entrypoint. The walk runs only when the caller is a
dispatcher: a few times per request. The opcodes involved exist unchanged from
7.0 to 8.6; 8.4's `INIT_PARENT_PROPERTY_HOOK_CALL` pairs with a `DO_FCALL` too.

**Frames.** An entrypoint that is observed as a function keeps its function
series and also gets `PP_FR_ENTRY`: its start is always taken (whatever
`sample_rate`), and at its end the full duration, CPU time
(`entrypoint_cpu`: the thread CPU clock at start and end) and memory peak go
to its entrypoint slot. An entrypoint that is not observed (excluded, such as
Symfony's `ErrorController` under `functions = app`) gets a transparent
frame: entrypoint series only, and no one's parent, so `find_parent` looks
past it and self time, leaf status and memory propagate to the observed
caller exactly as without entrypoints. With the Observer API, such a function
gets entrypoint-only handlers when its first call of the request comes from a
dispatcher; the `execute` backend checks every call. Each frame records the
entrypoint it runs in (inherited from the nearest open frame of any kind), for
labels and for the entrypoint's memory peak.

**Storage.** An entrypoint has its own slot, `kind = ENTRY`, apart from the
same function's slot, so inclusive and self time never share a counter. The
draft put these slots in the `max_functions` table; in a debug-mode Symfony
application with `functions = all` the table was full before the first
controller ran, and every entrypoint became `other`. Entrypoints therefore
have their own region, `max_entrypoints` (default 256) slots after the
function slots, with their own hidden `other` and retired slots and their own
recycling (4.3, per region). With `entrypoint_label_categories`, a function of
those categories is counted in a `kind = LABELED` slot per (function,
entrypoint), named `function<0x1f>entrypoint` and written with an `entrypoint`
label; those are in `max_functions`, and overflow to the category's `other`
as functions do. Their name-cache key mixes the function's key with the
entrypoint's name hash, so a recycled entrypoint slot never maps a pair to
another entrypoint.

**Errors per entrypoint** (`entrypoint_errors`, 1.1.0). The error callback
(3.5) finds the innermost open frame and its entrypoint slot, and adds 1 to a
slot named `level\x1fentrypoint` (kind `EP_ERR`) in the function region,
claimed like any slot: one probe of the shared table per error, never on the
call path. These slots are not functions: no category totals, never
recycled (folding them would add errors to a category's calls).

**Named entrypoints** (`entrypoints`, 1.3.0). A function whose display name
matches gets `PP_CE_NAMED` in the name cache, computed with its name like
`DISPATCHER` and `PASSTHROUGH`. `entry_call()` checks it first and answers
yes without walking up to the caller, so named entrypoints cost nothing per
call beyond the flag already loaded.

**Exceptions per entrypoint** (`entrypoint_exceptions`, 1.3.0). When an
entrypoint ends with `status="exception"`, `record_entry()` adds 1 to an
`EP_ERR` slot named `\x1eClass\x1fentrypoint`: the class of `EG(exception)`,
which `outcome()` has just read. The `\x1e` prefix tells them apart from error
levels, so they need no slot kind of their own and are bounded, never
recycled, like errors.

**Function calls per request** (1.4.0). Each frame already knows the open
entrypoint frame it runs in. `pp_begin` adds 1 to that frame's `ep_calls`, a
field of the thread's own shadow stack, so no shared line is touched per
call; `record_entry()` adds the total to the entrypoint slot's
`inner_calls`. A nested entrypoint counts as one call of the outer one, and
its own total is added to the outer one's at its end, as its time is.

**Retained memory** (1.3.0). `record_entry()` reads the heap size once more at
the end, as function ends do, and adds usage minus the start when it grew.

**Cost** (`bench/`, PHP 8.3, 2 CPUs): with `entrypoint_callers` set, about
8 ns more per observed call (10 ns when every call's caller is a dispatcher);
per request, about 0.1 µs per entrypoint, plus 0.4 µs for its CPU time. With
`entrypoint_callers` empty, one branch per call.

### 3.9 Connections

Which targets the application connects to, read where only the extension can
see it: the connect call's arguments, before DNS. `ss` and eBPF see IPs, and
the database sees "a client".

**Hooks.** A fixed list of connect functions from PHP's extension APIs (PDO,
mysqli, pgsql, phpredis, amqp, sockets and streams, Swoole's coroutine
clients) and two curl calls, `curl_exec` and `curl_multi_info_read`. These are
extension APIs, never framework code: the one rule holds. The name cache
(3.3) tags them with what to read (`pp_centry.conn`), computed with their
name, so other functions pay nothing. With the Observer API they get handlers
of their own, which also run the function handlers when the function is
observed; the `execute` backend checks the tag in `zend_execute_internal`.
Excluded or not, connect calls are hooked.

**Timing.** A connect call is timed from begin to end, every call (connects
are rare and slow next to a clock read). Open connect calls sit on a small
per-thread stack matched by frame pointer, like the shadow stack (3.2), so
interleaved coroutine connects keep their own times. A bailout during a
connect (a timeout) ends it as a failed connect: the observer ends open calls
itself, and the `execute` backend does it from `pp_abort_all`.

**Targets.** At the end of the call, while its arguments are still in the
frame, host and port are read and nothing else: the DSN's `host=`, `port=`
and `unix_socket=`, libpq's `host`/`hostaddr`/`port` or URI authority (user
info skipped), the host argument, `tcp://host:port`. This is a new, narrow
exception to "the extension does not inspect arguments" (10), for connect
calls only. A failed connect is `false` returned, an exception, or a bailout;
`mysqli::__construct` returns nothing and asks `mysqli_connect_errno()`.

**curl.** At the end of a transfer, the extension calls `curl_getinfo()`
(once for the array, once for `CURLINFO_NUM_CONNECTS`) and `curl_errno()`.
Its own calls run with a per-thread `quiet` flag that every handler checks
first, so they are not observed and can't recurse. `NUM_CONNECTS > 0` is a
new connection, otherwise reused; the cumulative times give the phases.
Errors 6, 7, 35, 60, and 28 before connecting, are failed connects, not
requests.

**Storage.** Targets have their own region of `max_targets` slots after the
entrypoint slots, `kind = CONN` (one per type, target and persistence, named
`type<0x1f>target<0x1f>0|1`) or `kind = HTTP` (one per curl target, its
request counters). A connect slot uses `calls[0]`/`calls[1]` for ok and
error and the duration fields for the connect time; an HTTP slot uses
`calls[0]`/`calls[1]` for new and reused and four 8-byte fields for the
phase sums. Hidden `target="other"` slots, one per type and persistence and
one for HTTP, take overflow and targets outside `connection_targets`. The
slot is found with the same lock-free claim (4.1) at every event: no cache,
since events are rare. Target slots are not recycled: `max_targets` and the
allowlist bound them.

**Not covered.** Stream wrappers (`file_get_contents('http://…')`) connect
inside C without a PHP call, and so does gRPC's core. Open connections and
their age (closing happens in `free_obj` handlers, not calls) are the next
phase.

**Cost** (`bench/connections.sh`, PHP 8.3, 2 CPUs): about 1 µs per connect
against 12 µs for a local TCP connect; nothing on any other call.


**Open connections** (`connection_lifetime`, 1.1.0). A successful connect
takes an entry of a shared table (`PP_MAX_OPEN` = 4096 entries of 16 bytes:
pid, target slot, opened at) with a CAS on its pid, and the thread remembers
the object or resource that holds the connection (up to 256). Closing is not
hooked: wrapping other extensions' `free_obj` handlers would mean swapping the
handlers of objects those extensions may check by pointer. Instead the
thread's list is checked against `EG(objects_store)` (same pointer at the same
handle, valid, same class, free not called) and `EG(regular_list)` (same
resource, same type) at each request end and, in workers whose request never
ends, on the hot path once a second, only when it holds connections. After a
request (post-deactivate) every object of it is gone, so the whole list is
freed. Explicit closes that leave the object alive (`mysqli::close`,
`Redis::close`, `pg_close`, `socket_close`, ...) are hooked like connects and
free at once. The listener frees the entries of dead pids at each scrape, and
a fork's child drops its copy of the list at its first call. The entry is
freed with a CAS from the taker's pid, so a late free never clears an entry
another process took since.


**curl's connections** (1.2.0). libcurl keeps connections in the handle's
cache and reports no close, so for `type="http"` an entry means "a connection
this handle can still reuse". The holder is the easy handle (`curl_exec`) or
the multi handle (`curl_multi_info_read`'s first argument); its liveness is
checked like any holder's. An entry also ends after 118 s idle (libcurl's
default `CURLOPT_MAXAGE_CONN`; `curl_setopt()` is not hooked, so other limits
are not seen). With `conn_id` in `curl_getinfo()` (PHP 8.5+, libcurl 8.2+)
entries are per connection id; without it, a new connect adds one (at most 5
per holder and target, libcurl's default cache) and a reuse refreshes them.
An easy handle runs one transfer at a time, so a new connect to a target it
already used means its cached ones were dead: they are dropped.

**Connections per entrypoint** (`entrypoint_connections`, 1.2.0). At a
connect's end, and a transfer's, a second slot named `<target slot
name>\x1f<entrypoint>` (kind `EPPAIR`) is added to, in the target region so
pairs never crowd out functions; when the region is full only the target's
own series count. The entrypoint is the innermost open frame's, found the way
errors find it (`pp_entry_label`). Connects only: nothing on ordinary calls.

### 3.10 Top functions and callers

**Top N series** (`function_metrics = top`, 1.4.0). Every observed function
still gets its slot, so the hot path is that of `function_metrics = 1`. The
listener chooses what to write: at each scrape it fills two sets, the
`function_series` plain function slots with the most `sum_ns` and those with
the most `mem_retained`, one partial selection each (N passes over the
function region; nothing is sorted). Membership is a bit in the listener's
own `seen[]` entry of the slot, so it is sticky by construction: it is only
cleared by `fold()`, when the slot is recycled. A slot outside both sets is
added into its category's `name="other"` at scrape time, so category totals
and sums over `name` stay exact. Each process group ranks its own slots;
pods may show different sets.

**Callers** (`caller_categories`, 1.4.0). The caller of a call is
`f->parent`, the nearest observed non-transparent frame that `find_parent()`
found at begin: with `functions = app`, the app's own function, since vendor
frames are not observed. At the end of a call of those categories,
`pp_end_fn()` counts it once more in a `kind = CALLER` slot named
`function\x1fcaller`, found through the name cache under a key mixed from
the function's key and the caller's (the caller's display name is built only
on a miss). These slots live in `max_functions`; when it is full they fall
back to a hidden `name="other",caller="other"` slot per category. They are
not more calls: no category totals, and `fold()` drops their counts instead
of adding them to the retired slot. With `top`, the listener ranks pairs by
`sum_ns` into a third set; the rest are sorted by function (a heapsort over
indexes, no allocation) and written as one `caller="other"` series per
function.

`kind` is 16 bits wide since 1.4.0: `CALLER` took the last bit of the old
byte, and the next collectors need their own.

### 3.12 Queries

**Queries** (`queries`, 1.6.0). The functions that run SQL are marked once
per function in the name cache, in the entry's spare byte (`query`), as
connects are (`conn`). At the end of such a call, `pp_query_end()` finds the
query's shape: a direct query's SQL is scanned (`sql_shape`: comments,
strings and parentheses skipped, stopping at the first table, at most
4 KiB); a prepare stores the shape in a direct-mapped per-thread table of 256
statements keyed by the statement object (pointer and handle), and an
execute looks it up. The shape and the caller (the frame below, as for
callers) give a key into a direct-mapped per-thread cache of 512 slots; the
slot name is built only on a miss. Query slots have their own region,
`max_queries`, mapped only when on, overflowing to one all-"other" slot.
They are not more calls: no category totals, and `fold()` drops them. With
`top`, a fourth ranked set (`TOP_QUERY`); the rest are grouped by all but
the caller, the same sort as caller pairs.

**Fingerprint** (`query_fingerprint`, 1.7.0). `normalize()` rewrites the
statement into a per-thread buffer (16 KiB, made at the first query):
literals, numbers and placeholders as `?`, `(?, ?)` collapsed to `(?)` and
`(?), (?)` to `(?)` as each `)` is written, comments and extra spaces
dropped. Its FNV-1a hash, 48 bits, is the `query_id`, a field of the query
slot's name before the caller (so `caller="other"` groups keep it). The
text goes once into a shared store of `max_queries` entries of 1 KiB,
claimed by `query_id` with a CAS, never freed; full, the id is `other`. A
thread maps each SQL string to its id through a direct-mapped table keyed by
the string's own hash (`zend_string_hash_val`), cached in the string by
PHP: a string run again is never normalized again.

### 3.11 Runs, liveness and lifecycle

**Run and linger** (`run_metrics`, `linger`, 1.5.0, CLI only). The first
request of the group (CAS on `run_state`) records the start; its RSHUTDOWN,
after the shutdown functions, records the end and `EG(exit_status)`, then
publishes `run_state = 2`. MSHUTDOWN of the process that started PHP sleeps
`linger` seconds before closing its end of the listener's pipe: the counts
were flushed at RSHUTDOWN, so the listener serves final values while it
waits. Other SAPIs never linger: a php-fpm master's shutdown and reloads go
through MSHUTDOWN.

**Liveness** (`entrypoint_liveness`, 1.5.0). A table of 1024 entries
(`pid`, thread token, entrypoint slot, start), made only when the setting is
on, mapped after the open-connections table. An entrypoint call takes a
free entry with a CAS on `pid` at its begin, starting at a place of its own
per thread, and frees it at its end. A thread that still holds entries at
request end (an abandoned coroutine) frees them by its token; the listener
frees those of dead processes, as for open connections. The last end time is
a gauge in the entrypoint's slot, held in the flush deltas like the last
duration.

**Lifecycle** (`worker_lifecycle`, 1.5.0). `pp_worker[1024]`, parallel to
`pids[]`, made only when the setting is on. A process's entry is reset when
it registers (its first call); each outermost entrypoint end adds one unit
and stores the heap usage. The listener reads the live ones.

## 4. Shared memory layout

One `MAP_SHARED|MAP_ANONYMOUS` mapping created at MINIT. Sizes at default
settings (`max_functions = 1024`):

| Region | Contents | Size |
|---|---|---|
| header | magic, layout version, slot size, max_functions, bucket bounds (ns), mode, collectors, category names, runtime counters (errors, gc, autoload, untimed calls, recycled slots), 1024 pid entries | 8 KiB |
| hidden "other" slots | one per category (32): calls of functions without their own series | 16 KiB |
| hidden "retired" slots | one per category (32): what recycled slots had counted (4.3) | 16 KiB |
| hidden entrypoint slots | `entrypoint="other"`, and what recycled entrypoint slots had counted (3.8) | 1 KiB |
| hidden caller slots | `name="other",caller="other"` per category: caller pairs over `max_functions` (3.10) | 16 KiB |
| hidden target slots | `target="other"` per connection type and persistence, and for HTTP requests (3.9) | 9.5 KiB |
| named slots | `max_functions` × 512 B | 512 KiB |
| entrypoint slots | `max_entrypoints` × 512 B, only with `entrypoint_callers` set (3.8) | 128 KiB when on |
| target slots | `max_targets` × 512 B, with `connections` on (the default) (3.9) | 128 KiB |
| open connections | 4096 × 16 B, only with `connection_lifetime` (3.9) | 64 KiB when on |
| **total** | | **692 KiB** (708,608 bytes, measured; 552 KiB in 0.3.0) |

At `max_functions = 4096` the total is ~2.05 MiB, and at the maximum 16384 it is ~8 MiB.

**Categories cost nothing on the hot path.** Every slot, named or hidden,
records its function's category. The listener sums all slots by category at
scrape time, so a call makes the same four atomic operations whether or not
categories are looked at. `name="other"` is the sum of the hidden slots. The
same goes for `php_prometheus_sampled_calls_total` (the bucket totals) and
`php_prometheus_functions_tracked`: they are computed at scrape time, with no
shared counter that every call would have to touch.

**Slots are claimed at a function's first recorded call**, not when it is
first seen. In `leaf` mode a function that never runs as a leaf never takes a
slot, so the table holds only the functions that actually report.

Slot, 512 bytes = 8 cache lines, laid out so one call touches the fewest lines:

```
line 0  hot   calls[ok, exception, abort], sum_ns, last_ns, cpu_ns, mem_peak, mem_retained
line 1-2 hot  buckets[16]  (up to 15 finite bounds + +Inf; written only with a histogram on)
line 3  opt   input_bytes, output_bytes, timed (calls measured), cpu_calls (CPU measured), inner_calls (entrypoints: calls made during them), v2: inflight, max_ns, self_ns
line 4  cold  hash, state, name_len, kind (16 bits since 1.4.0), category, gen, claimer_pid, v2: exemplar trace id + value
line 5-7 cold name[192]
```

The v2 fields are reserved now, so v2 needs no layout change. The header
carries a layout version anyway; the writers and the listener always come from
the same `.so`, so they cannot disagree.

### 4.1 Claiming a slot without a lock

The spec asked for a lock on first slot creation. A lock held by a process that
dies (fpm kills workers) is a problem in shared memory, so this design is
lock-free instead (a change from the spec):

1. Hash the display name and probe slots linearly from `hash % max_functions`.
2. `READY` with the same hash and name: use it.
3. `EMPTY`: CAS to `CLAIMING`, write the name, hash, category and claimer pid,
   then store `READY` with release ordering. An `EMPTY` slot ends the search:
   slots never go back to `EMPTY`.
3a. `TOMBSTONE` (a recycled slot, 4.3): not a match, and not the end of the
   search; the first one seen is claimed if the name isn't found further on.
   Losing the CAS for it means someone else just claimed it, maybe for this
   very name, so the search starts again. `RETIRING` is never a match either:
   a function whose slot is being recycled gets a new one.
4. `CLAIMING` by someone else: spin up to 10 ms, then re-check. If the claimer
   died mid-claim the slot stays `CLAIMING` and is skipped.
5. All slots taken: the function goes to its category's hidden slot, exported
   as `name="other"` and counted by `php_prometheus_overflow_calls_total`.

A claimer that is very slow (descheduled for over 10 ms) can, rarely, cause
the same name to get two slots. A slot claimed after such a skip is marked;
the listener merges it into the slot with the same name while writing a
scrape, so Prometheus never sees a duplicate series.

### 4.2 Memory ordering

| Access | Ordering | Why |
|---|---|---|
| counter and bucket adds | relaxed | each number is independent; nothing is published through it |
| `last_ns` store | relaxed | last-write-wins by definition |
| slot `state` publish (`READY`) | release | name and hash must be visible before the slot is used |
| slot `state` read | acquire | pairs with the release above |
| CAS `EMPTY -> CLAIMING`, `TOMBSTONE -> CLAIMING`, `READY -> RETIRING` | acq_rel | exactly one claimer, or one recycler |
| slot `gen` | relaxed | a stale read only delays a re-resolve by a call; the grace period in 4.3 covers it |

Histogram consistency: the listener reads one slot's buckets into locals and
derives `_count` from the bucket total, so `_count` and the buckets always
agree. `_sum` can lag by an in-flight call. That is normal for Prometheus client
libraries.

### 4.3 Recycling idle slots

Without recycling, a slot belongs to its function until the process group
restarts, and a long-running group (Swoole, RoadRunner, a php-fpm pool that is
never reloaded) fills the table with functions that ran once, sending new ones
to `name="other"`. Since 0.0.5 the listener frees slots, at scrape time, when:

- the table is over 90% full (fewer than a tenth of the named slots are free),
  so a table with room keeps every series; and
- a slot's call count hasn't changed for `slot_idle_expiry` seconds (default
  300; `0` turns recycling off), judged from the activity table the listener
  already keeps for gauge expiry.

It frees only as many slots as needed to get back to a tenth free, in two
steps, so no worker is writing to a slot when it is reused:

1. CAS `READY -> RETIRING`, and bump the slot's `gen`. Every process cache
   entry holds the `gen` it saw when it resolved its slot, and checks it on
   each call: one relaxed load from the slot's identity line, which is written
   only here (measured: no difference within the benchmark's noise). A
   mismatch resolves the function again, to a new slot. A `RETIRING` slot is
   still written in scrapes, so its series doesn't flap.
2. After a grace period (5 s, or `slot_idle_expiry` if shorter), at a later
   scrape: bump `gen` again (a cache that resolved the slot while step 1 was
   happening holds the first bump), move every counter into the category's
   hidden "retired" slot with an atomic exchange, clear the name and store
   `TOMBSTONE`.

The retired slots count in category totals and `php_prometheus_sampled_calls_total`
but in no `name` series, so **category counters never go down**: a counter
that dropped would look like a reset to `rate()` and show a false spike. The
recycled function's own series disappear; if it runs again it starts over at
0 in a new slot, which `rate()` handles like a restart.
`php_prometheus_recycled_slots_total` counts recycled slots.

What can go wrong: a worker descheduled for longer than the grace period
between its `gen` check and its adds puts those few counts into the retired
slot or, if the slot was claimed again meanwhile, into another function. A
stress test (8 workers, 200 functions rotating through a 64-slot table,
recycling every second, about 100 recycles per run) counted every call exactly
in its category.

## 5. The hot path

Per observed call, in the default configuration:

```
begin: read TSRM globals (ZTS only) -> sample? -> clock_gettime(MONOTONIC) -> push entry
end:   clock_gettime -> find entry -> parent.child_ns += d -> cache lookup (slot)
       -> 1 atomic add (calls) + 1 (timed) + 1 (sum) + 1 store (last) [+ 1 (bucket) with a histogram on] -> pop
```

- No heap allocation, no lock, no syscall: `CLOCK_MONOTONIC` is served by the
  vDSO on Linux x86_64 and aarch64.
- Bucket search: a branch-light scan over at most 15 bounds.
- Measured (`bench/README.md`, 0.0.5, a slow 2-CPU VM): about 115 ns added
  per observed call at the defaults, about 105 ns on PHP 7.4, and a few ns for
  a call that isn't observed. Nearly half of it is the two
  `clock_gettime(CLOCK_MONOTONIC)` reads (21 ns each through the vDSO on that
  VM). The design estimate was 60 to 90 ns; a faster machine lands closer to
  it.
- **Contention, the honest cost:** every worker adds to the same slot of a hot
  function, so its cache line moves between CPU cores. Measured
  (`bench/contention.sh`, 0.5.0, a 2-CPU VM): one worker 129 ns per call, two
  workers 402 ns each. The mitigations: default excludes for tiny functions,
  `sample_rate`, `include` lists, and `flush_interval` below.
- **`flush_interval` (0.5.0, on by default since 1.0.0): per-worker accumulation.** Each thread keeps a
  private copy of the slot table (`deltas`, calloc'd, so only touched pages
  cost memory) and a list of the slots it touched. The hot path adds to the
  copy with plain adds, and holds the last-value gauge there too (a store per
  call to a shared line moves it as much as an add does). `pp_flush()` adds
  each touched slot's counters to the shared one with the same atomics as
  before and stores the gauge, at every request end (RSHUTDOWN, which every
  SAPI has: the one rule holds), at thread end (GSHUTDOWN, ZTS), and on the
  hot path once `flush_interval` has passed since the last flush, checked
  against the monotonic clock the call's end already read: workers whose
  request never ends. With two workers the same function cost 140 ns per call
  (98.9 with one: plain adds are cheaper than atomic ones even alone).
  - A slot recycled since the copy's first count (an idle long-running
    worker): the copy holds the slot's gen at its first count, and a flush
    into a slot of another gen drops the counts instead of giving them to
    another function.
  - Fork: a child inherits its parent's copy. The first call in a new
    process (the WIPEONFORK flag) drops it, and every flush compares the
    copy's pid with `getpid()` and drops it on a mismatch (the fallback
    without WIPEONFORK), so no count is added twice.
  - Target slots (connections) stay direct atomics: one write per connect.

Registering an observer at all switches the VM to its observer-aware handlers,
which costs a little even for unobserved calls. So `enable=0` means the
observer is not registered at all: zero cost, not "cheap".

Optional collectors, taken only on sampled calls; `collect_cpu` is on by default, the histograms are off
(measured costs are in `bench/README.md`):

| Collector | What it records per call | Why it costs what it does |
|---|---|---|
| `collect_cpu` | thread CPU time during the call, for functions whose average timed duration so far is at least `cpu_min_duration` (default 1 ms; plain loads of the function's slot decide), counted in `cpu_calls` | `CLOCK_THREAD_CPUTIME_ID` is **not** in the vDSO: a real syscall, twice per call, about 350 ns: under 0.05% of a 1 ms function, most of a 2 µs one. Read inside the wall clock window (last at begin, first at end), so its own cost and the bookkeeping fall outside both, and capped at the duration: CPU never exceeds wall time |
| `collect_memory` | **peak**: highest PHP heap usage seen at function boundaries during the call, minus usage at its start; **retained**: usage at the end minus at the start, 0 when negative | reads the Zend heap's size field (`zend_memory_usage(0)`), no syscall, at the begin and end of every observed call while it is on |
| `collect_sizes` | first 16 arguments' and the return value's shallow size | reads arg count, then type plus `ZSTR_LEN` or `zend_hash_num_elements`; never calls `__toString` or touches object internals |

Memory, honestly: an exact per-call peak would mean resetting PHP's one
process-wide peak value at every call, which would break the application's own
`memory_get_peak_usage()`, or wrapping every allocation, which costs far more
than the budget. So peak is sampled at function boundaries: a call's highest
usage is the highest seen at any of its observed children's begins and ends and
at its own. Memory allocated and freed inside one built-in function with no
observed call inside it is not seen; anything alive at a boundary is. Only
memory managed by PHP counts, not memory a C library inside an extension
allocates itself.

## 6. Attribution modes

`php_prometheus.mode` = `self` (default since 0.0.5; was `leaf`) | `leaf` |
`inclusive`. One mode at a time, so series never double.

`self` is the default because, with `functions = app`, the observed functions
are the application's, and they call the database, a cache or an HTTP API, so
they are rarely leaves. In `self` mode a function's time is its own code plus
the unobserved library code and built-ins it calls, minus its observed calls:
the cost of that piece of the application. `leaf` remains the mode for "where
is time actually spent", best with `functions = all`.

| Mode | What is recorded | Answers |
|---|---|---|
| `leaf` | only calls during which no observed function was called | where time is actually spent (`PDOStatement::execute`, `curl_exec`, `json_decode`) |
| `self` | every call, duration = inclusive time minus observed children | which of my own functions to blame |
| `inclusive` | every call, full duration | how long a whole operation takes; full error rates |

Details:
- An excluded child is unobserved, so it does not disqualify its parent from
  being a leaf. `strlen` inside a function does not hide that function.
- Internal functions that call user code (`array_map`, `usort`,
  `call_user_func`) reach that code through `zend_call_function()`, which (8.2+,
  verified) notifies the observer with the internal frame as the caller. So
  `array_map` is not a leaf when its callback is observed, and its callback is
  attributed correctly. Direct C-to-C calls inside an extension are invisible
  and therefore never counted twice.
- In `leaf` mode a function that is sometimes a leaf and sometimes not (cache
  hit vs miss) is counted only when it was a leaf. Error rates in `leaf` mode
  cover leaf calls only. Documented on each metric.
- Sampling and `self`: a parent's self time needs its children's times. In
  `self` mode the sampling decision is made per subtree: once a frame is
  sampled, all its descendants are timed. `leaf` and `inclusive` sample each
  call independently. Every call is still counted in `php_function_calls_total`.
- Categories in `inclusive` mode can nest (a `db` call inside an `http` call is
  counted in both); in `leaf` mode they partition time cleanly. The [configuration](configuration.md#modes) page says
  which question each mode's category view answers.

## 7. The listener

### 7.1 What it is

A process forked at MINIT. It holds the shared mapping (inherited), the read
end of the liveness pipe, and its own listening socket. It runs a
single-threaded `poll()` loop (poll over epoll: at most 17 descriptors, and the
same code builds on macOS). It never calls into the Zend engine, never calls
malloc after startup, and never uses stdio. It reads the shared block, and
writes to it only to recycle idle slots (4.3).

Why raw syscalls only: the fork may happen in a multi-threaded process
(FrankenPHP's Go runtime, ZTS Apache). After such a fork, only async-signal-safe
calls are safe in the child. `socket`, `bind`, `listen`, `poll`, `accept`, `read`,
`write`, `close`, `mmap`, `clock_gettime` and `_exit` are all safe. Number
formatting is our own integer code: durations are stored as integer
nanoseconds and printed as `seconds.nanoseconds` with integer math, so no
`printf` and no float formatting are needed.

First things the child does: reset every signal disposition to default
(inherited handlers may point into a Go runtime that does not exist in the
child), close every inherited descriptor except the pipe, and, if it is root,
drop privileges (see 8).

### 7.2 Lifetime, without knowing the process manager

The write end of the liveness pipe stays open in every PHP process of the group
(inherited by fork, closed by `exec` thanks to `O_CLOEXEC`). The listener exits
when its `read()` on the pipe returns EOF, which happens exactly when the last
PHP process of the group is gone. This gives the right lifetime everywhere:

- php-fpm with `daemonize=yes`: the starting process exits, but the daemonized
  master still holds the write end, so the listener stays.
- php-fpm stop: master and workers exit, so the listener exits.
- A child started with `proc_open`/`exec` drops the write end at exec, so it
  cannot keep the listener alive.
- CLI script: the listener lives exactly as long as the script.

### 7.3 Reload and port conflicts

A php-fpm reload (`SIGUSR2`) re-executes the master. The new image runs MINIT
again, so it gets a new shared block and a new listener. The old listener keeps
the port until the old workers are gone. The new listener retries `bind()`
every second until the port is free: nothing announces a port becoming free,
so time is the event here. Between the two, the old one keeps serving. No
`SO_REUSEPORT`, because two listeners answering at random would mix two
process groups in one time series.

Prometheus sees the counters drop to 0 after a reload or restart. That is a
counter reset, and `rate()` and `increase()` handle it by design.

The same retry covers a real conflict (two PHP installations sharing a port,
or a CLI command started while php-fpm holds it). The first 30 seconds are
quiet: a reload's old listener lets go within seconds, and a command that only
inspects PHP (`php-fpm -m`, `-i`, `-t`) ends long before. After that the
listener logs one warning to stderr, naming `errno 98` as a port held by
another process, which reaches the SAPI's error log in most setups, and keeps
retrying, backing off from 1 to 30 seconds. It never fails a request: the
application runs the same with or without a listener.

The listener also writes the startup line ([configuration](configuration.md#settings)): the effective
settings, the chosen function hook and why, once the group has lived 10
seconds. The line is built at MINIT, before the fork, and the listener only
writes it, so it stays free of engine calls after the fork. Starting the
listener lazily, at the first request, was considered and left out: a fresh
pod would refuse scrapes until its first request, and choosing which process
of a group owns the port would need to know the process manager.

### 7.4 One port per process group

Each process group (one MINIT) has one shared block and needs its own port. For
fpm, Apache and Swoole the group is the whole server. RoadRunner starts each
PHP worker as a separate CLI process, so each worker is its own group and
needs its own port. The extension supports this without special code:
`listen` accepts a port range (`127.0.0.1:9970-9999`) and takes the first free
port. Pairing it with Prometheus service discovery is documented in [runtimes](runtimes.md#roadrunner-and-other-one-process-per-worker-runtimes).
Short-lived CLI scripts (composer, crons) also start a listener; that is
harmless but wasteful, so [runtimes](runtimes.md#short-lived-cli-commands) recommends `php_prometheus.enable=0` in the
CLI ini, or `-d php_prometheus.enable=0`, where the CLI is not a long-running worker.

### 7.5 HTTP

- Serves `GET /metrics` (Prometheus text format 0.0.4) and `GET /healthz`
  (`ok`). Anything else gets 404, and non-GET methods get 405.
- HTTP/1.0 semantics, `Connection: close`.
- Fixed limits: request head 4 KiB, read timeout 5 s, write timeout 10 s,
  16 concurrent connections (more are accepted and closed at once). They are
  compile-time constants in `pp_http.c`; no deployment so far needs them as
  settings.
- Streaming: the response is written from the shared block through a 24 KiB
  buffer per connection, one function's block at a time, using a cursor
  (metric family, slot index). A scrape never builds the full body in memory.
  The buffers live in the listener only: about 450 KiB with all 16
  connections busy, and untouched (so not resident) in PHP processes. With
  1024 functions the body is about 2 MB.
- Optional bearer token, compared in constant time.

## 8. Failure and threat analysis

| What can go wrong | What happens | Why it is acceptable or how it is prevented |
|---|---|---|
| listener crashes | scrapes fail; PHP is unaffected | separate process, PHP never waits on it |
| listener is slow or stuck | scrapes time out; PHP is unaffected | PHP only writes memory, never talks to the listener |
| worker killed mid-call | that call is lost; counters stay | atomics have no half-written state that matters |
| worker killed mid-claim | one slot stays `CLAIMING`, skipped | 4.1 |
| fatal error, exit, timeout | open frames recorded as `abort` | 3.4 |
| shared block full | new functions go to `other`, counted | bounded by design |
| shadow stack full | calls counted, not timed, counted as untimed | 3.2 |
| invalid ini value | startup warning naming the setting; default used | never fails PHP startup |
| port taken | listener retries every second, one warning | 7.3 |
| fpm master runs as root | listener drops to `php_prometheus.user` (default `nobody`) right after fork, and sets `PR_SET_NO_NEW_PRIVS` | a network-facing process never runs as root |
| metrics endpoint exposed | off until `enable = 1`; binds 0.0.0.0 by default (for scraping in containers); `listen = 127.0.0.1:…` or a token where the host is reachable from outside | 7.5 |
| token leaks via `phpinfo()` or `ini_get()` | token is read from a file (`auth_token_file`) by the listener, not from an ini value | a change from the spec's `.auth_token`, flagged here |
| argument values in labels | never: labels are names (functions, entrypoints, connection targets, query tables and operations). With `query_fingerprint`, statements are normalized before they are stored: literals, numbers and placeholders become `?`, double-quoted text included; they do show the schema, which is why it is off by default | cardinality and privacy |
| slowloris / huge requests | read timeout, 4 KiB head limit, connection cap | 7.5 |
| reading arguments for sizes | type and length only, no `__toString`, no object reads | 5 |

## 9. Cardinality

Since 0.0.2 the defaults follow nginx-prometheus-module: gauges instead of
histograms, gauges that expire, and no series of zeros.

Per function, at default settings:

| Series | Count |
|---|---|
| `php_function_calls_total{status="ok"}` | 1 |
| `php_function_calls_total{status="exception"}`, `{status="abort"}` | 0 each, until the first one happens |
| `php_function_duration_seconds_total` | 1 |
| `php_function_duration_seconds` (last value) | 1 while the function had a call within `gauge_expiry`, else 0 |
| memory peak, memory retained, input, output (on by default since 0.0.5) | up to 4, each once it is above 0 |
| **default, active function** | **up to 7** (6 when idle) |
| + cpu | 1 more |
| + `duration_histogram` (14 bounds + `+Inf`, `_sum`, `_count`) | 17 more |

**Why gauges and expiry:** a histogram multiplies every function by its
bucket count. The last-value gauge is one series, answers "how long does this
take right now", and is left out of a scrape once its function has had no call
for `gauge_expiry` seconds (default 15, the usual scrape interval), so a quiet
function doesn't keep a stale value alive. Activity is tracked by the
listener: at each scrape it compares every slot's call count with the
previous scrape's, so the hot path pays nothing for expiry.

**Why counters don't expire:** a counter that disappears and comes back loses
increments in `rate()` and `increase()`: a function called once every ten
minutes would show up for one scrape, and a 5-minute window would hold a
single sample. So counters stay, but a counter series is written only once its
value is above 0, which removes the thousands of zero series (unused
outcomes, empty categories and error levels, an empty `other`) without losing
anything. `zero_series = 1` brings them back for those who want every label
value present from the start.

Since 0.0.5 a function has up to 7 series by default instead of 3, but with
`functions = app` far fewer functions get one: in a framework application
most functions are the framework's and PHP's own.

Worst case = series per function × `max_functions`:

| max_functions | default (active) | zero_series, both histograms and every collector on |
|---|---|---|
| 1024 | about 7,000 | 27,648 |
| 4096 (default) | about 28,000 | 110,592 |

Measured (0.0.2): a scrape of 200 active functions wrote 632 series (37 KiB) at the
defaults, and 4,803 (326 KiB) with zero series and both histograms on.

`php_prometheus_overflow_calls_total` shows when `max_functions` is too small;
then raise it, add generated code to `exclude_paths`, or narrow `include`.
Recommendation ([metrics](metrics.md#cardinality)): start with the defaults, look at
`php_prometheus_functions_tracked`, then add your framework's generated code
to `exclude_paths` and, if `other` still grows, write an `include` list for
the namespaces you own.

## 10. Categories

Each function gets one category when its cache entry is created, so a call pays
nothing extra for its category: the category counters are updated next to the
slot counters. Category rollups keep working when function-level metrics are
limited by `include`.

Built-in rules match **PHP extension APIs only**, never framework classes, per
the rule in section 1:

| Category | Patterns (case-insensitive globs) |
|---|---|
| db | `PDO::*`, `PDOStatement::*`, `mysqli*`, `pg_*`, `SQLite3*`, `MongoDB\Driver\*`, `oci_*` |
| cache | `Redis::*`, `RedisCluster::*`, `Memcached::*`, `apcu_*` |
| http | `curl_*` |
| net | `stream_socket_*`, `fsockopen`, `socket_*`, `stream_select`, `gethostbyname*`, `dns_*` |
| fs | `fopen`, `fread`, `fwrite`, `fgets`, `file`, `file_get_contents`, `file_put_contents`, `file_exists`, `is_file`, `is_dir`, `stat`, `mkdir`, `unlink`, `rename`, `scandir`, `glob`, `realpath` |
| regex | `preg_*` |
| json | `json_*` |
| serialize | `serialize`, `unserialize`, `igbinary_*`, `msgpack_*`, `var_export` |
| crypto | `hash*`, `openssl_*`, `sodium_*`, `password_*`, `random_bytes`, `md5`, `sha1`, `crc32` |
| compress | `gz*`, `zlib_*` |
| sleep | `sleep`, `usleep`, `time_nanosleep`, `Swoole\Coroutine::sleep`, `Swoole\Coroutine\System::sleep` |
| proc | `exec`, `shell_exec`, `system`, `passthru`, `proc_open`, `proc_close`, `popen`, `pclose` |
| other | everything else |

Swoole's coroutine clients are in the categories too: `Swoole\Coroutine\MySQL::*`
and `Swoole\Coroutine\PostgreSQL::*` (`db`), `Swoole\Coroutine\Redis::*`
(`cache`), `Swoole\Coroutine\Http\Client::*` and `Swoole\Coroutine\Http2\Client::*`
(`http`), `Swoole\Coroutine\Client::*` and `Swoole\Coroutine\Socket::*`
(`net`). They are extension APIs, and with `functions = app` an uncategorized
built-in is not observed, so without them a coroutine's waiting would vanish.

Since 0.0.5 a category also decides whether a built-in is observed at all by
default (section 3.3): a built-in worth seeing should have one.

`file_get_contents` on a URL counts as `fs`. The extension does not inspect
arguments to tell the two apart (connect calls are the one exception, 3.9,
and they read host and port only). Documented.

Users extend the map without recompiling:

```ini
php_prometheus.categories = "queue:AMQPChannel::*,AMQPQueue::*;db:Doctrine\DBAL\*"
```

User rules are checked before built-in ones; the first match wins. A category
name is `[a-z0-9_]{1,16}`, and there are at most 32 categories in total (16
before 0.0.5), 13 of them built in, so users can add 19. Beyond that the setting is rejected with a
startup warning and only the built-in categories are used. A function a user
rule matches is observed even when `functions = app` would leave it out.

## 11. Configuration

All settings are `PHP_INI_SYSTEM` (they shape shared memory and the hooks, so
they cannot change at runtime). An invalid value logs a startup warning naming
the setting and uses the default.

| Setting | Default | Valid values |
|---|---|---|
| `php_prometheus.enable` | `0` | bool; `0` registers no hook at all |
| `php_prometheus.function_hook` | `auto` | `auto`, `observer` (8.x only), `execute`; see 3.1 and 3.7 |
| `php_prometheus.listen` | `0.0.0.0:9970` | `host:port`, `host:port-port`; empty disables the listener |
| `php_prometheus.mode` | `self` | `self`, `leaf`, `inclusive` |
| `php_prometheus.functions` | `app` | `app`: user functions outside `exclude_paths` and categorized built-ins; `all` |
| `php_prometheus.exclude_paths` | `*/vendor/*,*/var/cache/*` | comma-separated globs on the defining file's full path |
| `php_prometheus.app_categories` | `db,cache,http,net,fs,proc,sleep` | categories whose built-ins `functions = app` observes |
| `php_prometheus.app_constructors` | `0` | bool: with `functions = app`, observe constructors defined in the app's code |
| `php_prometheus.include` | empty (all) | comma-separated globs on display names |
| `php_prometheus.exclude` | `strlen,count,sizeof,is_*,array_key_exists,in_array,defined,constant,get_class,spl_object_id,spl_object_hash,func_get_args,method_exists,property_exists,function_exists` | same |
| `php_prometheus.sample_rate` | `1` | integer 1 to 1000000; 1 = time every call |
| `php_prometheus.max_functions` | `4096` | 64 to 16384 |
| `php_prometheus.function_metrics` | `0` | `0`, `1`, `top` (3.10) |
| `php_prometheus.function_series` | `10` | 1 to 1000; with `function_metrics = top` (3.10) |
| `php_prometheus.caller_categories` | empty | categories whose calls are counted by caller (3.10) |
| `php_prometheus.queries` | `0` | bool (3.12) |
| `php_prometheus.max_queries` | `512` | 16 to 4096; its own region, only with `queries` on |
| `php_prometheus.query_fingerprint` | `0` | bool, with `queries` (3.12) |
| `php_prometheus.run_metrics` | `0` | bool, CLI only (3.11) |
| `php_prometheus.linger` | `0` | 0 to 3600 seconds, CLI only (3.11) |
| `php_prometheus.entrypoint_liveness` | `0` | bool, with entrypoints on (3.11) |
| `php_prometheus.worker_lifecycle` | `0` | bool (3.11) |
| `php_prometheus.buckets` | `0.00005,0.0001,0.00025,0.0005,0.001,0.0025,0.005,0.01,0.025,0.05,0.1,0.25,0.5,1` | 1 to 15 increasing seconds |
| `php_prometheus.auth_token_file` | empty (no auth) | path readable at startup |
| `php_prometheus.user` | `nobody` | user the listener switches to if started as root |
| `php_prometheus.collect_cpu` | `1` | bool |
| `php_prometheus.cpu_min_duration` | `0.001` | seconds; with `collect_cpu`, the CPU clock is read only for functions averaging this long (5); `0`: every timed call |
| `php_prometheus.collect_memory` | `1` | bool |
| `php_prometheus.collect_sizes` | `1` | bool |
| `php_prometheus.categories` | empty | see section 10 |
| `php_prometheus.max_stack` | `512` | 64 to 8192, shadow-stack entries per thread (64 bytes each) |
| `php_prometheus.last_duration` | `1` | bool: the last-value gauge |
| `php_prometheus.gauge_expiry` | `15` | 0 to 86400 seconds; 0: gauges never expire |
| `php_prometheus.slot_idle_expiry` | `300` | 0 to 2592000 seconds; a function's slot is recycled after this long without a call, while the table is over 90% full; 0: never |
| `php_prometheus.duration_histogram` | `0` | bool |
| `php_prometheus.category_histogram` | `0` | bool |
| `php_prometheus.zero_series` | `0` | bool: write series whose value is 0 too |
| `php_prometheus.entrypoint_callers` | Symfony's `HttpKernel::handleRaw` | comma-separated globs on display names (3.8) |
| `php_prometheus.entrypoint_passthrough` | empty | same |
| `php_prometheus.entrypoint_cpu` | `1` | bool; only with `entrypoint_callers` set |
| `php_prometheus.entrypoint_histogram` | `0` | bool |
| `php_prometheus.entrypoint_label_categories` | empty | categories whose functions get an `entrypoint` label |
| `php_prometheus.max_entrypoints` | `256` | 16 to 4096; its own region, only with `entrypoint_callers` set |
| `php_prometheus.connections` | `1` | bool: connect calls and curl transfers (3.9) |
| `php_prometheus.connection_targets` | empty (all) | comma-separated globs on `target` |
| `php_prometheus.max_targets` | `256` | 16 to 4096; its own region, only with `connections` on |
| `php_prometheus.connection_histogram` | `0` | bool |

Port 9970 is not yet registered on Prometheus's default-port-allocations
wiki page; registering it is a follow-up after 0.0.1.

## 12. Metrics

Function level (labels `name` and, since 0.0.6, `category`: the function's
one category, so it adds no series; `name="other"` is one series per category):
- `php_function_calls_total{name,category,status}`, `status` = `ok|exception|abort`
- `php_function_duration_seconds_total{name}`: total time of sampled calls,
  as the mode measures it. Average per call: divide by calls (by
  `calls / sample_rate` when sampling).
- `php_function_duration_seconds{name}`, gauge (`last_duration`, on): the
  duration of the most recent sampled call in any worker (last write wins),
  left out after `gauge_expiry` seconds without a call. This answers the open
  question: per-worker would multiply cardinality, and max-over-window is
  already a v2 metric (`max_duration`).
- `php_function_duration_seconds_histogram{name}` (`duration_histogram`, off):
  for percentiles.
- `php_function_cpu_seconds_total` and `php_function_cpu_calls_total` (off by
  default; the calls whose CPU was read, `cpu_min_duration`),
  `php_function_memory_peak_bytes_total` and
  `php_function_memory_retained_bytes_total` (section 5),
  `php_function_input_size_total`, `php_function_output_size_total` (on by
  default since 0.0.5; shallow:
  string length, array element count, other types 0). Averages per call come
  from PromQL: `rate(x[5m]) / rate(php_function_calls_total[5m])`.
- `name="other"` has calls, total time and the collectors, but no gauge: its
  hidden slots can't tell which of them was most recent.

The names follow nginx-prometheus-module: the plain `_seconds` name is the
last-value gauge and the histogram carries a `_histogram` suffix. That also
keeps the counter `…_duration_seconds_total` and the histogram in different
metric families, which strict OpenMetrics parsers require.

Entrypoint level (with `entrypoint_callers`, 3.8; always inclusive, every
call timed): `php_entrypoint_calls_total{entrypoint,status}`,
`php_entrypoint_duration_seconds_total{entrypoint}`, the last-value gauge
`php_entrypoint_duration_seconds{entrypoint}`,
`php_entrypoint_duration_seconds_histogram{entrypoint}`
(`entrypoint_histogram`, off), `php_entrypoint_cpu_seconds_total{entrypoint}`
(`entrypoint_cpu`, on) and `php_entrypoint_memory_peak_bytes_total{entrypoint}`
(`collect_memory`). `entrypoint="other"` is the hidden slot. With
`entrypoint_label_categories`, function series of those categories carry an
`entrypoint` label too (`""` outside any entrypoint).

Connections (with `connections`, on, 3.9):
`php_connections_opened_total{type,target,persistent,status}`, `status` =
`ok|error`; `php_connection_connect_seconds_total{type,target,persistent}`,
the last-value gauge `php_connection_connect_seconds` and
`php_connection_connect_seconds_histogram` (`connection_histogram`, off);
`php_http_client_requests_total{target,connection}`, `connection` = `new|reused`;
`php_http_client_phase_seconds_total{target,phase}`, `phase` =
`dns|connect|tls|ttfb`. `target="other"` is the hidden slots.

Category: `php_category_calls_total{category}`,
`php_category_duration_seconds_total{category}`, and
`php_category_duration_seconds_histogram{category}` (`category_histogram`, off).

Runtime: `php_errors_total{level}`, `php_gc_runs_total`,
`php_gc_collected_total`, `php_autoload_calls_total`,
`php_autoload_seconds_total`.

About the extension itself: `php_prometheus_functions_tracked`,
`php_prometheus_max_functions`, `php_prometheus_entrypoints_tracked` and
`php_prometheus_max_entrypoints` (with entrypoints on), `php_prometheus_targets_tracked`,
`php_prometheus_max_targets` and `php_prometheus_targets_overflow_total` (with
connections on), `php_prometheus_overflow_calls_total`,
`php_prometheus_sampled_calls_total`, `php_prometheus_untimed_calls_total`,
`php_prometheus_workers` (processes that ran code and are still alive, so an
fpm master that never serves a request is not counted),
`php_prometheus_scrape_duration_seconds` (the previous scrape's),
`php_prometheus_shm_bytes`, `php_prometheus_info{version,php_version,mode,function_hook,type}`
(`php_version` is the running engine's, since 0.2.4; before, the headers' the
`.so` was built with).

Naming: the original idea used `php_function_call_count` and
`php_function_process_duration`. These follow Prometheus conventions instead:
`_total` for counters, `_seconds` and `_bytes` for units.

`php_function_calls_total` counts every observed call; the duration metrics
count sampled calls only. With `sample_rate=1` the two agree.

## 13. Open questions from the spec, answered

1. **Where does the listener live under php-fpm?** In a process forked from the
   master at MINIT, not per worker. Port conflicts and reloads: 7.3.
2. **Double counting between backends or internal-calls-internal?** One hook
   per function type, chosen at compile time (3.1). Internal-to-internal C
   calls are invisible; internal-to-user calls go through
   `zend_call_function()` and are attributed with the internal frame as the
   caller (6).
3. **Reset or aging when workers die?** None. The shared block belongs to the
   process group, so counters stay monotonic while any process lives. When the
   group restarts, Prometheus sees a counter reset, which `rate()` handles. Dead
   pids are dropped from `php_prometheus_workers` at scrape time
   (`kill(pid, 0)`, in the listener).
4. **Last-write-wins for last duration?** Yes, documented (12).
5. **Names for traits, anonymous classes, generators?** 3.3. Generators keep
   their function's name; each resume segment is one observation (3.1).
6. **Self mode across generators and exceptions?** The frame-keyed shadow stack
   (3.2): a yield ends the segment like a return, an exception runs every end
   handler, and a bailout ends open frames through `end_all`, with a full reset
   at request shutdown as the safety net.
7. **Negative net allocation?** Replaced by two measures (5): retained memory,
   clamped at 0, and peak memory during the call, which is never negative.
8. **Acquire/release vs relaxed?** 4.2.
9. **Extending categories without recompiling?** The
   `php_prometheus.categories` ini setting (10).

## 14. Changes from the original spec, for approval

| Spec | This design | Reason |
|---|---|---|
| PHP 7.1+ with an `execute_ex` backend | PHP 8.1+, Observer API plus 8.1's `execute_internal`; PHP 7.0 to 7.4 added back later (0.1.0, 0.2.0) through a separate `zend_execute_ex` backend chosen at compile time (3.6) | agreed; less code, JIT-friendly, no load-order issues on 8.x; PHP 7 came back because applications still on 7.4 asked for it |
| `status=ok\|exception` | `ok\|exception\|abort` | exit, fatal and timeout would otherwise be recorded wrongly |
| request metrics, per-request memory peak | left out | not true in worker-mode runtimes (rule in 1) |
| lock on first slot creation | lock-free CAS claim | a dead lock holder in shared memory blocks everyone |
| `max_functions` default 4096 | 1024, then 4096 again (unreleased) | 1024 was too few for a framework app's own code in an hour; slots are only used, and series only written, for functions that run, and `slot_idle_expiry` (300 s) frees idle ones |
| `.auth_token` | `.auth_token_file` | an ini value leaks through `phpinfo()` |
| dedicated thread or forked helper | always a forked helper | one design for every SAPI; isolation from PHP |
| epoll | poll | at most 17 descriptors; builds on macOS |
| added | `.user`, `.max_stack`, port ranges, `untimed_calls_total` | root safety, bounded memory, RoadRunner |
| PHP 8.1 to 8.4 | 8.1 to 8.6 | 8.5 and 8.6 were released meanwhile; the suite passes on both |
| `php_function_alloc_bytes_total` (net growth) | `memory_peak_bytes_total` and `memory_retained_bytes_total` | what a call needs while working, and what it leaves behind (5) |
| configurable listener limits | fixed: 4 KiB head, 5 s read, 10 s write, 16 connections | no deployment needs them as settings yet; easy to expose later |
| histogram on by default (0.0.1) | last-value gauge with expiry and a total-time counter; histograms opt-in; no zero series (0.0.2) | scrape size: about 3 series per active function instead of 21, like nginx-prometheus-module |
| an entrypoint is a function its dispatcher calls (draft, 0.3.0) | called through a callable: a dynamic call site, an internal frame or a passthrough in between (3.8) | otherwise every helper, event and constructor a kernel calls was an entrypoint |
| entrypoint slots in `max_functions` (draft, 0.3.0) | their own region, `max_entrypoints` | functions filled the table before the first controller ran |
| every function observed, `leaf` mode, memory and size collectors off (0.0.4) | the application's own functions and categorized built-ins, `self` mode, memory and size collectors on (0.0.5) | the series people read are the application's; about a third of the overhead on a request-shaped workload |

## 15. Platforms

Linux first (x86_64, aarch64). macOS builds for development: `MAP_ANON` works,
`poll` works, `CLOCK_THREAD_CPUTIME_ID` exists, and `PR_SET_NO_NEW_PRIVS` is
skipped. The `CLOCK_MONOTONIC` read there is not verified to be as cheap as on
Linux's vDSO. Windows is out of scope.

## 16. Repository layout

```
config.m4                  phpize entry point (must sit at the root)
package.xml                PECL package description
src/
  php_prometheus.c/.h      module entry, settings, MINIT/MSHUTDOWN, globals
  pp.h                     the one internal header: shared layout, config, per-thread state
  pp_hooks.c               observer + 8.1 execute_internal, shadow stack, recording
  pp_shm.c                 shared block, lock-free slot claim, pid table
  pp_names.c               display names, cache, globs, categories
  pp_runtime.c             errors, gc, autoload
  pp_http.c                listener process and exposition
tests/                     .phpt; integration/ runs real php-fpm
bench/                     reproducible overhead benchmark
docs/                      this file, cost.md (cost and trade-offs) and decisions/
.github/workflows/         ci.yml (matrix), release.yml (tag-driven)
CHANGELOG.md  LICENSE (Apache-2.0)  README.md  Dockerfile.example
```

CI matrix: PHP 7.0 to 7.4 and 8.1 to 8.6 × NTS/ZTS (glibc, plus musl for
7.0, 7.4 and 8.4), each without opcache, with opcache and with the tracing JIT
(where PHP has one), plus sanitizer jobs and jobs that run the test app under
php-fpm (7.0, 7.4, 8.1, 8.4, 8.6), FrankenPHP and Swoole. Release: a tag
`vX.Y.Z` builds the `.so` for every PHP minor × NTS/ZTS × amd64/arm64 and
attaches them to the GitHub release.
