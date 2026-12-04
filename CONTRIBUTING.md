# Contributing

Thanks for helping. Open an issue before large changes, so we can agree on the approach first. [docs/design.md](docs/design.md) explains how the extension works and why; read the parts your change touches.

## Develop

```bash
phpize && ./configure --enable-php-prometheus
make CFLAGS="-O2 -g -Wall -Wextra -Werror"
NO_INTERACTION=1 make test
```

With opcache and the tracing JIT (on PHP 8.5+ opcache is built in, so leave out `zend_extension`):

```bash
NO_INTERACTION=1 TEST_PHP_ARGS="-d zend_extension=opcache -d opcache.enable_cli=1 -d opcache.jit=tracing -d opcache.jit_buffer_size=64M" make test
```

Integration tests against real servers:

```bash
tests/integration/fpm.sh /usr/sbin/php-fpm8.3 modules/php_prometheus.so
tests/integration/swoole.sh path/to/swoole.so modules/php_prometheus.so
tests/integration/frankenphp.sh path/to/frankenphp modules/php_prometheus.so
```

Overhead:

```bash
bench/run.sh php modules/php_prometheus.so
```

## Rules the code keeps

- No code path knows which framework, SAPI or process manager is running.
- The hot path (every observed call) allocates nothing, takes no lock and makes no syscall besides vDSO clock reads. Measure before and after any change there with `bench/run.sh`.
- The listener uses raw syscalls only: it may run after a fork from a multi-threaded process.
- Every metric means exactly what its `# HELP` line says; a new label never takes unbounded values.
- Every setting is a `php_prometheus.*` ini entry with a documented default; an invalid value warns and falls back, never fails PHP startup.
- Nothing the README's [Stability](README.md#stability) section keeps changes in a 1.x release: no renamed or removed metric, label or setting, no changed default.

## Pull requests

- One topic per PR, with a test for every behavior change; a bug fix starts with a test that fails without it.
- CI builds with `-Werror` on PHP 8.1 to 8.6, NTS and ZTS, runs the tests without opcache, with opcache and with the JIT, under AddressSanitizer and UndefinedBehaviorSanitizer, and under php-fpm, Swoole and FrankenPHP.
- Use [Conventional Commits](https://www.conventionalcommits.org/) subjects: `type(scope): description`.
- Describe what changes for users in `CHANGELOG.md`.

## Releases

1. Add a `## X.Y.Z` section to `CHANGELOG.md`, and set `X.Y.Z` in `src/php_prometheus.h` and `package.xml`.
2. Push to `main` and wait for CI.
3. Push an annotated tag; its message becomes the release title after the dash:

   ```bash
   git tag -a vX.Y.Z -m "what it brings" && git push origin vX.Y.Z
   ```

The release workflow checks that the tag, the source, `package.xml` and the changelog agree, runs CI, builds and tests a `.so` for every PHP minor × NTS/ZTS × glibc/musl × amd64/arm64 in the official PHP images, and publishes the GitHub release with that changelog section as its notes. To redo a release for an existing tag: Actions → Release → Run workflow.
