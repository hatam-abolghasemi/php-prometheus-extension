#!/bin/sh
# Build the extension inside an official PHP image (Debian or Alpine) and run
# the test suite. Used by CI and by the release, so both build the same way.
# usage (in the container, repo at /src): build.sh [--no-test]
set -eu
cd /src
if command -v apk >/dev/null; then
  apk add --no-cache $PHPIZE_DEPS linux-headers >/dev/null
else
  # The PHP 7 images are on Debian releases Debian has retired: bullseye's
  # index still lists security updates whose files are gone (404), and
  # stretch and buster are only on archive.debian.org. Try the image's own
  # sources, then the release's main repository alone, then the archive.
  apt_install() {
    apt-get "$@" update -qq >/dev/null 2>&1 && apt-get install -y -qq $PHPIZE_DEPS >/dev/null 2>&1
  }
  apt_lists() { ls /etc/apt/sources.list /etc/apt/sources.list.d/*.list 2>/dev/null || true; }
  if ! apt_install; then
    echo "apt: the image's sources failed; retrying with the main repository only"
    for f in $(apt_lists); do sed -i '/security/d; /-updates/d' "$f"; done
    if ! apt_install; then
      echo "apt: retrying with archive.debian.org"
      # stretch's own keys have expired; the archive is also signed with
      # newer Debian keys, which CI mounts read-only at /host-keyrings from
      # the runner's debian-archive-keyring package (Ubuntu, verified by apt)
      for k in /host-keyrings/debian-archive-*.gpg; do
        case "$k" in *removed-keys*|*'*'*) continue ;; esac
        cp "$k" "/etc/apt/trusted.gpg.d/host-$(basename "$k")"
      done
      for f in $(apt_lists); do
        sed -i 's|https\{0,1\}://deb\.debian\.org/|http://archive.debian.org/|g; s|https\{0,1\}://httpredir\.debian\.org/|http://archive.debian.org/|g' "$f"
      done
      apt-get -o Acquire::Check-Valid-Until=false update -qq
      apt-get install -y -qq $PHPIZE_DEPS
    fi
  fi
fi
docker-php-ext-install -j"$(nproc)" pcntl >/dev/null 2>&1   # for the multi-process test
phpize >/dev/null
./configure --enable-php-prometheus >/dev/null
make -j"$(nproc)" CFLAGS="-O2 -g -Wall -Wextra -Werror"
# The .so must load on older glibc systems (Ubuntu 22.04, Debian 12, RHEL 8...):
# fail if it needs anything newer than glibc 2.17. musl builds have no versions.
newest=$(objdump -T modules/php_prometheus.so | grep -o 'GLIBC_2\.[0-9]*' | sed 's/GLIBC_2\.//' | sort -n | tail -1)
if [ -n "$newest" ] && [ "$newest" -gt 17 ]; then
  echo "php_prometheus.so needs GLIBC_2.$newest:"
  objdump -T modules/php_prometheus.so | grep "GLIBC_2\.$newest"
  exit 1
fi
[ "${1:-}" = "--no-test" ] && exit 0
# opcache is a shared zend_extension up to PHP 8.4, always built in from 8.5;
# where the image doesn't ship it built (PHP 7.4), build it first
OPC=""
if ! php -n -r 'exit(extension_loaded("Zend OPcache") ? 0 : 1);'; then
  so="$(php -r 'echo ini_get("extension_dir");')/opcache.so"
  # built, but not enabled for every run: the runs below load it themselves
  [ -f "$so" ] || { docker-php-ext-install opcache >/dev/null 2>&1 \
    && rm -f "$PHP_INI_DIR/conf.d/docker-php-ext-opcache.ini"; } || true
  OPC="-d zend_extension=$so"
fi
JIT="$OPC -d opcache.enable_cli=1 -d opcache.jit=tracing -d opcache.jit_buffer_size=64M"
# 8.1.0 to 8.1.2 use the zend_execute_ex backend, which opcache's JIT refuses
# (it turns itself off with a startup warning): no JIT run there
php -n -r 'exit(PHP_VERSION_ID >= 80100 && PHP_VERSION_ID <= 80102 ? 0 : 1);' && JIT=""
for args in "" "$OPC -d opcache.enable_cli=1" ${JIT:+"$JIT"}; do
  echo "== make test ${args:-without opcache}"
  NO_INTERACTION=1 REPORT_EXIT_STATUS=1 TEST_PHP_ARGS="$args" make test TESTS="-q --show-diff tests/"
done
# PHP 8: the zend_execute_ex backend too (PHP 7's, and 8.1.0 to 8.1.2's by default)
if php -n -r 'exit(PHP_VERSION_ID >= 80000 ? 0 : 1);'; then
  args="$OPC -d opcache.enable_cli=1 -d php_prometheus.function_hook=execute"
  echo "== make test $args"
  NO_INTERACTION=1 REPORT_EXIT_STATUS=1 TEST_PHP_ARGS="$args" make test TESTS="-q --show-diff tests/"
fi
