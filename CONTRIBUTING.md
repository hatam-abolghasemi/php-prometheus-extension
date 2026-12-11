# Contributing

Thanks for helping. Open an issue before large changes, so we can agree on the approach first. [docs/design.md](docs/design.md) explains how the extension works and why; the [maintainer docs](docs/maintainers/README.md) explain where that lives in the code, the rules every change keeps, and checklists for common changes. Read the parts your change touches.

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

Overhead per call, and memory per php-fpm worker:

```bash
bench/run.sh php modules/php_prometheus.so
bench/memory.sh /usr/sbin/php-fpm8.3 modules/php_prometheus.so
```

The build CI runs, in an official PHP image (PHP 7.0 and the newest 8.x catch most breakage):

```bash
docker run --rm -v "$PWD:/src" php:7.0-cli-alpine /src/.github/scripts/build.sh
```

## Rules the code keeps

[docs/maintainers/rules.md](docs/maintainers/rules.md): PHP comes first, no framework in the code, a small hot path, pay as you go, bounded labels, a listener that never runs PHP, every setting kept, metrics that mean what they say, numbers measured, and nothing [docs/stability.md](docs/stability.md) keeps changes in a 1.x release.

## Pull requests

- One topic per PR, with a test for every behavior change; a bug fix starts with a test that fails without it.
- CI builds with `-Werror` on PHP 7.0 to 7.4 and 8.1 to 8.6, NTS and ZTS, runs the tests without opcache, with opcache and with the JIT, under AddressSanitizer and UndefinedBehaviorSanitizer, and under php-fpm, Swoole and FrankenPHP.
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
