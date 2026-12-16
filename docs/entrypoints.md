# Entrypoints

Per-endpoint metrics: which controller or route is slow, and what it spends its time on.

Function metrics say which code is slow; entrypoint metrics say which
endpoint, as the application sees it. An entrypoint is a function a
dispatcher calls through a callable, like the controller a framework's kernel
resolved for a request, or a function [named](#named-entrypoints) in
`php_prometheus.entrypoints`, like a console command's `execute()`. Its series
are always inclusive (everything it called, whatever `mode` is) and every call
is timed: calls by outcome, total time, the last call's duration, memory peak
and retained, and CPU time. With the nginx or ingress
latency next to it, `sidecar latency - entrypoint latency` is time spent
before PHP ran the controller: queueing, bootstrap, too few workers.

The default names Symfony's dispatcher, so Symfony apps get entrypoints with
no setting. For other frameworks set yours, or set it empty to turn
entrypoints off. Nothing in the extension's code chooses what to measure by framework: these
are settings, checked against the frameworks' own source. (The code does
name the framework it finds loaded, in the labels of `php_prometheus_info`,
and nothing else.)

```ini
; Symfony 2.8 to 7.4 (the default)
php_prometheus.entrypoint_callers = "Symfony\Component\HttpKernel\HttpKernel::handleRaw"

; Laravel 5.1 to 12: controllers, and closure routes before and after 9.x
php_prometheus.entrypoint_callers = "Illuminate\Routing\ControllerDispatcher::dispatch,Illuminate\Routing\Route::runCallable,Illuminate\Routing\CallableDispatcher::dispatch"
php_prometheus.entrypoint_passthrough = "*::callAction"
```

How a call is recognized: walking up from the called function, internal
frames (`call_user_func_array`) and `entrypoint_passthrough` frames are
skipped; the first remaining frame must match `entrypoint_callers` and be
calling through a callable decided at runtime (`$controller(...$args)`,
`call_user_func_array()`, `$controller->{$method}()`), or through one of the
skipped frames. That is what tells the controller apart from the dispatcher's
own calls: `handleRaw` also calls `filterResponse()`, constructs events and
calls the event dispatcher, and none of those is an entrypoint.

- A controller outside the app's code (Symfony's `ErrorController`, a
  bundle's controller) is still an entrypoint, without function series of its
  own. With the Observer API it is seen when its first call in a request comes
  from a dispatcher, which is how controllers are called.
- Sub-requests (`forward()`, error rendering) are entrypoints of their own;
  the outer one keeps its inclusive time.
- Octane (Swoole, RoadRunner, FrankenPHP) goes through the same kernel and
  router: the presets work unchanged.
- Closure routes are named `{closure}@<file>:<line>`, one series each.
- Entrypoints have their own `max_entrypoints` table: functions over
  `max_functions` never take their place. Beyond it, `entrypoint="other"`.
- `entrypoint_label_categories = "db,cache,http"` answers "which endpoint is
  hammering the database" without traces: functions of those categories get
  an `entrypoint` label (`""` outside any entrypoint). That is one series per
  pair, in `max_functions`. It is the default without a `type`; every type
  sets it empty, so set it explicitly (`db` is often enough) to have it
  with `api`, `worker` or `cron`.
- CPU time is the thread's CPU clock, read at the start and end of each
  entrypoint call, inside the wall clock window, so it never exceeds the
  duration and `duration - cpu` (waiting) is never negative. Under
  coroutines (Swoole) every coroutine that ran on the thread in between
  counts too: an upper bound there.
- `entrypoint_callers = "*"` (or any glob of only wildcards) makes every
  function called through a callable an entrypoint: event listeners,
  container factories, autoloaders. The extension warns at startup; use the
  presets above.

- Memory retained (`php_entrypoint_memory_retained_bytes_total`) is heap
  usage at the call's end minus at its start, when it grew. In a worker or
  under Octane, an entrypoint whose retained memory per call stays above 0
  is the one that leaks.

Cost: about 8 ns per observed call for the check with `entrypoint_callers`
set, and per request about 0.1 µs per entrypoint plus 0.4 µs for its CPU time
(`bench/`, [cost](cost.md)).

## Named entrypoints

Some units of work are called by a fixed method name, not through a
callable: Symfony Console's `Command::run()` calls `$this->execute()`, so a
command is never an entrypoint by its caller. Name those functions directly:

```ini
; Symfony Console commands (or your own namespace)
php_prometheus.entrypoints = "App\Command\*::execute"
```

A function whose display name matches is an entrypoint whoever calls it,
with the same series, `max_entrypoints` table and nesting as the others. It
works alongside `entrypoint_callers`; set `entrypoint_callers` empty if you
want named ones only. The match is decided once per function, in the name
cache, so it adds nothing per call. Keep the globs narrow: `entrypoints = *`
makes every function an entrypoint, and the extension warns at startup.

## Workers and commands

The unit of work of a queue consumer is the message handler, and of a
console command the command. Presets, checked against each framework's
source. `type = worker` sets the Messenger and Laravel queue ones below, and
`type = cron` the command ones, as defaults: a value written in php.ini
replaces them.

```ini
; Symfony Messenger 5.4 to 8.x: every handler, whatever its method is named
php_prometheus.entrypoint_callers = "Symfony\Component\Messenger\Middleware\HandleMessageMiddleware::handle,Symfony\Component\Messenger\Middleware\HandleMessageMiddleware::callHandler"

; Laravel queues: jobs with their own handle(), and queued listeners
php_prometheus.entrypoints = "App\Jobs\*::handle,App\Listeners\*::handle"

; Symfony Console: classic commands, and invokable ones (7.3+)
php_prometheus.entrypoints = "App\Command\*::execute,App\Command\*::__invoke"
```

- **Messenger** calls each handler through a callable, `$handler($message)`
  up to 6.1 and `$handler(...$arguments)` from 6.2, so the middleware is a
  dispatcher. The handler is wrapped in `Closure::fromCallable()`, which the
  extension names after the method it wraps: the series is
  `App\MessageHandler\SendMail::__invoke`, or `App\MessageHandler\Resize::onResize`
  for `#[AsMessageHandler(method: 'onResize')]`, never `{closure}` (tested).
  Keep the Symfony default caller too in an app that also serves HTTP.
- **Laravel queues** call a job's `handle()` through the container
  (`BoundMethod::call`), which also runs service providers' `boot()` and
  Artisan commands: as a caller preset it would catch all of them. Name the
  jobs instead. A job dispatched to a separate handler class (`Bus::map`) is
  named by that class's method.
- **Invokable commands** (Symfony 7.3+) are called through
  `Closure::fromCallable()` too, and named after `__invoke`.

Check for `php_entrypoint_calls_total` after a few messages; if a handler
doesn't show, name it.

## Liveness

`php_prometheus.entrypoint_liveness = 1` (on with `type = worker`) answers
"is it stuck?". Counters only move when a call ends, so a handler blocked
for 20 minutes shows nothing until it ends; liveness shows it while it runs:

```
php_entrypoints_in_progress{entrypoint="App\\MessageHandler\\Import::__invoke"} 1
php_entrypoint_oldest_in_progress_seconds{entrypoint="App\\MessageHandler\\Import::__invoke"} 1212.4
php_entrypoint_last_end_time_seconds{entrypoint="App\\MessageHandler\\SendMail::__invoke"} 1765450912.137
```

- `in_progress`: calls running now, over every worker of the group.
- `oldest_in_progress_seconds`: how long the oldest of them has run. Alert
  on it above the longest a handler should take.
- `last_end_time_seconds`: when the last call ended. `time() -` it is how
  long nothing of that kind has finished: a consumer that stopped consuming.
- Aggregated per process group, no `pid` label. Each entrypoint call in
  progress takes an entry in a shared table of 1024 per group (24 KiB, made
  only when the setting is on), with one atomic compare-and-swap at its
  start and one at its end; per function call it costs nothing. Calls beyond
  1024 at once are counted in `php_prometheus_entrypoints_untracked_total`.

## Connections per entrypoint

`php_prometheus.entrypoint_connections = 1` adds connects and curl transfers
by entrypoint: which endpoint opens a new database connection on every
request, and what that costs it. See
[connections by entrypoint](connections.md#by-entrypoint).

## Errors per entrypoint

`php_errors_total` says how many deprecations or warnings PHP raised, not
where. With

```ini
php_prometheus.entrypoint_errors = 1
```

each error is also counted by the entrypoint whose call raised it:

```
php_entrypoint_errors_total{entrypoint="App\\Controller\\OrderController::show",level="user_deprecated"} 3120
php_entrypoint_errors_total{entrypoint="",level="deprecated"} 41
```

`entrypoint=""` is outside any entrypoint (bootstrap, a kernel event
listener before the controller, a CLI command). Errors are counted before
`error_reporting`, `@` and error handlers apply, as in `php_errors_total`.
One series per level and entrypoint that raised it, in `max_functions`; when
that table is full, the error still counts in `php_errors_total`.

## Exceptions per entrypoint

`status="exception"` says a call threw, not what. With

```ini
php_prometheus.entrypoint_exceptions = 1
```

(on with any [type](configuration.md#types)), each entrypoint call that ends
with an exception is also counted by that exception's class:

```
php_entrypoint_exceptions_total{entrypoint="App\\MessageHandler\\SendInvoice::__invoke",class="App\\Exception\\PaymentDeclined"} 12
php_entrypoint_exceptions_total{entrypoint="App\\Command\\ImportCommand::execute",class="Doctrine\\DBAL\\Exception\\ConnectionLost"} 1
```

Only the exception that escapes the entrypoint counts, not ones thrown and
caught inside it. A nested entrypoint counts its own escaping exception;
the outer one counts it again only if it escapes the outer call too.
Classes come from code, so they are bounded; they share the table of
`max_functions` with errors per entrypoint, and when it is full the call still
counts as `status="exception"`. An anonymous class is named after its parent,
`RuntimeException@anonymous`, on PHP 7 as on PHP 8.

