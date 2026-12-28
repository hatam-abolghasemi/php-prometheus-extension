# PHP versions and runtimes

One source tree builds for PHP 7.0 to 7.4 and 8.1 to 8.6, NTS and ZTS,
glibc and musl, amd64 and arm64. PHP 8.0 is not supported. What differs
between them is decided at compile time (`PHP_VERSION_ID`) or at MINIT
(`pp_cfg.hook`), never per call.

## The matrix

| What | Where it runs |
|---|---|
| Build with `-Werror`, then the suite without opcache, with opcache, with the tracing JIT | CI `build`: every PHP minor × NTS/ZTS on glibc, plus musl for 7.0, 7.4 and 8.4, and 8.1.2 for the engine bug below (`.github/scripts/build.sh`, the same script the release uses) |
| The suite with `function_hook = execute` on PHP 8 | same job, after the three runs |
| AddressSanitizer and UndefinedBehaviorSanitizer, both hooks | CI `sanitizers`, PHP 8.4 |
| php-fpm with a real app (`tests/integration/fpm.sh`) | CI `fpm`: 7.0, 7.4, 8.1.2, 8.1, 8.4, 8.6 |
| Swoole coroutines, FrankenPHP worker mode | CI `swoole`, `frankenphp` |
| glibc 2.17 symbol check | `build.sh`: the `.so` must load on Ubuntu 22.04, Debian 12, RHEL 8 |

Locally, the same build runs in the official images:
`docker run --rm -v "$PWD:/src" php:7.0-cli-alpine /src/.github/scripts/build.sh`.
Run at least PHP 7.0 and the newest 8.x before a release: most breakage
shows on one end.

## Traps already hit

Each one cost a release or a crash. The test or check that holds it is
named; keep it.

| Trap | What happened | Held by |
|---|---|---|
| A system header missing on old libcs | after a file split, `kill()` compiled on glibc 2.39 (another header pulled `signal.h` in) and failed with `-Werror` on PHP 7.0's Alpine image. Every file includes the system headers it calls into itself | the 7.0 musl build in CI |
| PHP 8.1.0 to 8.1.2 observers | `ReflectionAttribute::newInstance()` runs a constructor through a call frame on the C stack, and the Observer API reads it after the call or a fatal error: every php-fpm worker crashed when a framework built its container at runtime ([php-src #81430](https://bugs.php.net/bug.php?id=81430)). Those versions use the `execute` backend by default | `031-attribute-instantiation`, `032-attribute-bailout`, the 8.1.2 CI job |
| PHP 7 frames | the `zend_execute_ex` wrapper's frame is freed when the call returns, so the function and the return value pointer are read at begin, never after | `006-generator`, `033-function-hook-execute` |
| Functions a call frees | a `__call` trampoline is freed by its own call, and a closure over a built-in clears the frame's `func`: reading either at the end crashed. The `execute` hook skips trampolines (the magic method is observed by itself) and ends closures and built-ins from a held copy | `109-freed-functions-execute`, `110-builtin-closures-execute` |
| PHP 7 generators | a generator frame's return slot holds the Generator object, not a zval; reading it as a value crashed once enough generators were alive. Resumes never read it | `006-generator` |
| PHP 7.0 and 7.1 closures | before 7.2 there is no flag for `Closure::fromCallable()` closures: they are told apart by name (`is_closure()` in `pp_names.c`), so Messenger handlers and invokable commands keep their method's name | `072-entrypoint-messenger-shape` |
| Anonymous classes on 7.0 to 7.3 | named after a memory address that differs between processes: one series per worker for one class. Named `Parent@anonymous` | `005-names`, `063-entrypoint-exceptions` |
| Opcache removes trivial calls | a function whose body opcache inlines or removes at compile time is never called, so never counted: tests use functions opcache keeps | the opcache runs of the suite |
| The JIT and `zend_execute_ex` | opcache's JIT turns itself off when `zend_execute_ex` is replaced (PHP 7, 8.1.0 to 8.1.2, `function_hook = execute`) | `build.sh` skips the JIT run on 8.1.0 to 8.1.2 |
| Swoole without `fiber_mock` | Swoole switches coroutines without telling the Observer API, which then loses observed calls and can crash at request end; `function_hook = auto` picks the `execute` hook there and warns | `tests/integration/swoole.sh`, with and without `fiber_mock` |
| Forking from a threaded process | FrankenPHP and ZTS Apache start the listener from a multi-threaded process: only async-signal-safe calls after the fork | ASAN and the FrankenPHP job |
| Tests on PHP 7.0 | test code may not use arrow functions, typed properties, nullable types or `[]` destructuring | every PHP 7.0 job |
| Ports in tests | `run-tests` runs 4 tests at once: two tests on one listener port fail at random | a port no other test uses, per new test |

## Runtimes

The user-facing notes (what to set for Swoole, RoadRunner, FrankenPHP, short
CLI commands) are in [runtimes.md](../runtimes.md). The code never names a
runtime; it reacts to what the engine does (a request start and end, a
fork, a thread start and end).
