#!/bin/sh
# Build the extension inside an official PHP image (Debian or Alpine) and run
# the test suite. Used by CI and by the release, so both build the same way.
# usage (in the container, repo at /src): build.sh [--no-test]
set -eu
cd /src
if command -v apk >/dev/null; then
  apk add --no-cache $PHPIZE_DEPS linux-headers >/dev/null
else
  # PHP 7 images are Debian stretch, buster or bullseye: once their mirrors
  # move to the archive, apt-get update fails there; fall back to it
  if ! apt-get update -qq >/dev/null 2>&1; then
    sed -i 's|deb.debian.org|archive.debian.org|g; /security.debian.org/d; /-updates/d' /etc/apt/sources.list
    apt-get -o Acquire::Check-Valid-Until=false update -qq >/dev/null
  fi
  apt-get install -y -qq $PHPIZE_DEPS >/dev/null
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
for args in "" "$OPC -d opcache.enable_cli=1" \
            "$OPC -d opcache.enable_cli=1 -d opcache.jit=tracing -d opcache.jit_buffer_size=64M"; do
  echo "== make test ${args:-without opcache}"
  NO_INTERACTION=1 REPORT_EXIT_STATUS=1 TEST_PHP_ARGS="$args" make test TESTS="-q --show-diff tests/"
done
