# Runtimes and PHP versions

What differs under PHP 7, PHP 8.1.0 to 8.1.2, Swoole, RoadRunner and short CLI commands.

## PHP 7

PHP 7.0 to 7.4 have no Observer API, so the extension hooks calls the older way,
by wrapping `zend_execute_ex` as Xdebug and Tideways do. Everything works
as on PHP 8, with these differences:

- `php_errors_total` counts the errors that reach PHP's own error handler:
  every fatal error, and others unless a user error handler (most frameworks
  install one) took them. PHP 8 reports every error raised.
- Argument and return sizes count a return value only when the caller uses
  it.
- Calls run one C function deeper each, so very deep recursion reaches the C
  stack limit sooner, as with Xdebug; it ends as a PHP fatal error. With another extension that wraps
  `zend_execute_ex`, both work; which one sees a call first depends on load
  order.
- A call that isn't observed still passes through the wrapper: about 4 to
  6 ns, about what the engine's observer check costs on PHP 8.
- Not tested under Swoole (its 4.x versions support PHP 7); FrankenPHP needs
  PHP 8.2 anyway.
- Before 7.2, a closure made by `Closure::fromCallable()` is named like any
  closure, by its file and line, not after the function it wraps.

Anonymous classes get the same `class@anonymous@<file>:<line>` names on every
version (7.0 to 7.3 name them internally after a memory address, which
differs between processes).

The last PHP 7 release, 7.4, has had no security fixes since November 2022. PHP 8.0 is not
supported: the extension has never been built or tested against it, and it
is out of support too.

## PHP 8.1.0 to 8.1.2

These releases crash, with any extension that uses the Observer API, when an
attribute's constructor runs through `ReflectionAttribute::newInstance()`
while another observed call is open: the engine reads a call frame it built
on the C stack ([php-src #81430](https://bugs.php.net/bug.php?id=81430),
fixed in 8.1.3). Symfony and Laravel instantiate attributes when they build
their container, so with a container compiled at runtime (debug mode, or a
cache not warmed at build time) every worker crashed on its first request.

On these releases `function_hook = auto` therefore uses the `execute` backend,
the one PHP 7 uses, with the same [differences](#php-7). One more: opcache's
JIT refuses extensions that replace `zend_execute_ex`, so where the JIT is
configured it turns itself off with a startup warning (it is off by default on
8.1, `opcache.jit_buffer_size = 0`).

Ubuntu 22.04 ships 8.1.2 and backported the fix in `8.1.2-1ubuntu2.15`, which
still reports 8.1.2. On a fixed package, `function_hook = observer` gives the
faster hook back. Updating PHP is the better fix.

## Swoole

Set `swoole.enable_fiber_mock = On`. Without it, Swoole doesn't tell the PHP
engine when it switches coroutines, and the engine's Observer API, which this
extension and others like OpenTelemetry use, loses track of open calls:
calls go uncounted and the process can crash at shutdown. With it on, every
mode is exact under interleaved coroutines.

Without it, `function_hook = auto` picks the `execute` hook, which keeps no
engine-side chain and is safe there, and warns at startup. The JIT then turns
itself off, so setting `swoole.enable_fiber_mock = On` is still the better
fix. This is the only place the extension looks at which runtime is loaded,
as it looks at the PHP version for 8.1.0 to 8.1.2.

## RoadRunner and other one-process-per-worker runtimes

Each worker is its own process group with its own listener. Give
`listen` a port range (`0.0.0.0:9970-9999`): each worker takes the first free
port, and Prometheus scrapes the range.

## Short-lived CLI commands

Every PHP process group starts its own listener, which lives as long as the
group. That's what you want for long-running CLI workers (queue consumers,
Swoole servers). A one-shot command usually ends before Prometheus scrapes it;
for a cron you want metrics from, keep the process up after the work and count
each run from 0 in the queries ([workloads](workloads.md#cron-stay-up-to-be-scraped)):
no Pushgateway needed.

For commands you don't want metrics from, like `composer` or `cache:clear`, it
is harmless (when the port is taken, for example by php-fpm, the listener
retries quietly and warns once only if the command still runs after 30
seconds) but wasteful, so turn it on only where it is needed: put
`php_prometheus.enable = 1` in php-fpm's configuration
(`/etc/php/8.3/fpm/conf.d/`) or the cron's own ini, rather than one shared by
every SAPI. Where one ini serves both (a container image), turn it off per
command: `php -d php_prometheus.enable=0 bin/console cache:clear`.
