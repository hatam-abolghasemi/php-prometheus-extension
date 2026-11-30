#!/bin/sh
# Installs the prebuilt php_prometheus.so that matches this machine's PHP
# (version, NTS/ZTS, glibc/musl, amd64/arm64) from a GitHub release, and
# enables it.
#
#   curl -fsSL https://raw.githubusercontent.com/hatam-abolghasemi/php-prometheus-extension/main/install.sh | sh
#
# Environment:
#   PHP=/usr/bin/php8.3   the PHP to install for (default: php on PATH)
#   VERSION=0.0.5         release to install (default: the latest)
#   INI=/path/file.ini    where to write the ini file (default: PHP's scan dir)
#   ENABLE=0              copy the .so but write no ini file
set -eu

REPO=hatam-abolghasemi/php-prometheus-extension
PHP=${PHP:-php}
ENABLE=${ENABLE:-1}

die() { echo "install.sh: $*" >&2; exit 1; }
command -v "$PHP" >/dev/null 2>&1 || die "$PHP not found; set PHP=/path/to/php"
command -v curl >/dev/null 2>&1 || die "curl is needed"

phpv=$("$PHP" -n -r 'echo PHP_MAJOR_VERSION, ".", PHP_MINOR_VERSION;')
ts=$("$PHP" -n -r 'echo PHP_ZTS ? "zts" : "nts";')
case "$phpv" in 7.[0-4]|8.[1-6]) ;; *) die "PHP $phpv is not supported (7.0 to 7.4, 8.1 to 8.6)";; esac

case "$(uname -m)" in
  x86_64|amd64) arch=amd64 ;;
  aarch64|arm64) arch=arm64 ;;
  *) die "CPU $(uname -m) is not supported (x86_64, aarch64)" ;;
esac

if [ -f /etc/alpine-release ] || ldd --version 2>&1 | grep -qi musl; then libc=musl; else libc=glibc; fi

# Every release carries SHA256SUMS; it names each .so with its version, so the
# latest release's files are found without the GitHub API or HTML pages.
if [ -n "${VERSION:-}" ]; then
  base="https://github.com/$REPO/releases/download/v${VERSION#v}"
else
  base="https://github.com/$REPO/releases/latest/download"
fi
dir=$("$PHP" -r 'echo ini_get("extension_dir");')
[ -d "$dir" ] || die "extension_dir $dir does not exist"

tmp=$(mktemp)
trap 'rm -f "$tmp" "$tmp.sums"' EXIT
curl -fsSL -o "$tmp.sums" "$base/SHA256SUMS" || die "cannot download $base/SHA256SUMS"
line=$(grep -E " php_prometheus-[0-9.]+-php$phpv-$ts-$libc-$arch\.so\$" "$tmp.sums" | head -n 1)
[ -n "$line" ] || die "no build for PHP $phpv $ts $libc $arch in $base"
want=${line%% *}
name=${line##* }
echo "PHP $phpv $ts, $libc, $arch: $name"

curl -fsSL -o "$tmp" "$base/$name" || die "cannot download $base/$name"
got=$( (sha256sum "$tmp" 2>/dev/null || shasum -a 256 "$tmp") | cut -d' ' -f1)
[ "$want" = "$got" ] || die "checksum mismatch for $name"
cp "$tmp" "$dir/php_prometheus.so"
chmod 644 "$dir/php_prometheus.so"
echo "installed $dir/php_prometheus.so"

[ "$ENABLE" = 1 ] || exit 0
# Debian and Ubuntu packages: one ini in mods-available, enabled for every SAPI (cli, fpm, apache2)
mods=/etc/php/$phpv/mods-available
if [ -z "${INI:-}" ] && [ -d "$mods" ] && command -v phpenmod >/dev/null 2>&1; then
  [ -e "$mods/php_prometheus.ini" ] && echo "kept $mods/php_prometheus.ini (already there)" || {
    printf '; priority=90\nextension=php_prometheus.so\n; settings: https://github.com/%s#settings\n' "$REPO" > "$mods/php_prometheus.ini"
    echo "wrote $mods/php_prometheus.ini"
  }
  phpenmod -v "$phpv" php_prometheus
  INI=$mods/php_prometheus.ini
else
  if [ -z "${INI:-}" ]; then
    scan=$("$PHP" --ini | sed -n 's/^Scan for additional .ini files in: *//p')
    [ -n "$scan" ] && [ "$scan" != "(none)" ] || die "PHP has no ini scan dir; set INI=/path/to/file.ini"
    INI="$scan/php_prometheus.ini"
  fi
  [ -e "$INI" ] && echo "kept $INI (already there)" || {
    printf 'extension=php_prometheus.so\n; settings: https://github.com/%s#settings\n' "$REPO" > "$INI"
    echo "wrote $INI"
  }
fi
"$PHP" -m | grep -qx php_prometheus || die "PHP does not load the extension; see $INI"
echo "php_prometheus $("$PHP" -r 'echo phpversion("php_prometheus");') is on; restart php-fpm (or your server) to load it"
