# Install

How to install the extension, what it runs on, and how to check it works.

## Install

Prebuilt `.so` files for every PHP minor × NTS/ZTS × glibc/musl × amd64/arm64
are attached to each [release](https://github.com/hatam-abolghasemi/php-prometheus-extension/releases),
with `SHA256SUMS`; [`install.sh`](../install.sh) picks the right one. By hand,
copy the one matching `php -v` into `php-config --extension-dir`, then:

```ini
; /etc/php/8.3/mods-available/php_prometheus.ini (or conf.d/)
extension=php_prometheus.so
```

From source:

```bash
phpize && ./configure --enable-php-prometheus && make && make test && sudo make install
```

In a container, see also [Dockerfile.example](../Dockerfile.example).

Turn it on (it is off until this is set), then restart PHP:

```ini
php_prometheus.enable = 1
```

Check it is on:

```bash
php -m | grep php_prometheus
curl -s 127.0.0.1:9970/metrics | head
```

## Compatibility

| | Supported | Tested in CI | Notes |
|---|---|---|---|
| PHP | 7.0 to 7.4, and 8.1 to 8.6 (not 8.0) | all, and 8.1.2 | a function that is not observed still costs a few ns per call: about 7 ns on 8.2+ (the engine's own observer check), 11 ns for built-ins on 8.1 (observed through `zend_execute_internal`), 4 to 6 ns on 7.x; PHP 7 and [8.1.0 to 8.1.2](runtimes.md#php-810-to-812) have limits of their own |
| Thread safety | NTS and ZTS | both | |
| OS and libc | Linux with glibc 2.17 or newer (back to CentOS 7), or musl (Alpine) | both | macOS builds for development |
| CPU | x86_64, aarch64 | both | |
| Opcache and JIT | yes | without opcache, with opcache, with the tracing JIT | on 8.x `zend_execute_ex` is replaced only with `function_hook = execute`, the default on [8.1.0 to 8.1.2](runtimes.md#php-810-to-812), and the JIT then turns itself off |
| php-fpm | yes | workers, reload, bailouts (memory limit, `exit()`, an attribute's constructor), daemonize, stop | |
| FrankenPHP | classic and worker mode | both | |
| Swoole | yes | coroutines and worker processes | needs `swoole.enable_fiber_mock = On` ([Swoole](runtimes.md#swoole)) |
| RoadRunner and other one-process-per-worker runtimes | yes | no | give `listen` a port range ([RoadRunner and other one-process-per-worker runtimes](runtimes.md#roadrunner-and-other-one-process-per-worker-runtimes)) |
| Apache `mod_php`, CLI workers | yes | CLI only | |
| Frameworks | any: nothing is framework-specific | plain PHP | recipes for Symfony and Laravel under [What is tracked](configuration.md#what-is-tracked); debug modes are normal input, a container compiled on the first request included |
| Other Observer API extensions (Xdebug, OpenTelemetry, Tideways, New Relic, Datadog) | side by side, any load order | no | |
