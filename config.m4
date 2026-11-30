PHP_ARG_ENABLE([php_prometheus],
  [whether to enable php_prometheus],
  [AS_HELP_STRING([--enable-php-prometheus], [Enable php-prometheus-extension])],
  [no])

if test "$PHP_PHP_PROMETHEUS" != "no"; then
  AC_MSG_CHECKING([for PHP 8.1 or newer])
  pp_vernum="$PHP_VERSION_ID"
  if test -z "$pp_vernum" && test -n "$PHP_CONFIG"; then
    pp_vernum=`$PHP_CONFIG --vernum 2>/dev/null`
  fi
  if test -z "$pp_vernum" || test "$pp_vernum" -lt 80100; then
    AC_MSG_ERROR([php-prometheus-extension needs PHP 8.1 or newer])
  fi
  AC_MSG_RESULT([yes])

  PHP_NEW_EXTENSION(php_prometheus,
    [src/php_prometheus.c src/pp_shm.c src/pp_names.c src/pp_hooks.c src/pp_runtime.c src/pp_http.c],
    $ext_shared,, [-DZEND_ENABLE_STATIC_TSRMLS_CACHE=1 -D_GNU_SOURCE -fvisibility=hidden -Wall -Wextra])
  PHP_ADD_BUILD_DIR([$ext_builddir/src])
  PHP_ADD_INCLUDE([$ext_srcdir/src])
fi
