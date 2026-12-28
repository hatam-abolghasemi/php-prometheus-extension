PHP_ARG_ENABLE([php_prometheus],
  [whether to enable php_prometheus],
  [AS_HELP_STRING([--enable-php-prometheus], [Enable php-prometheus-extension])],
  [no])

if test "$PHP_PHP_PROMETHEUS" != "no"; then
  AC_MSG_CHECKING([for PHP 7, or 8.1 or newer])
  pp_vernum="$PHP_VERSION_ID"
  if test -z "$pp_vernum" && test -n "$PHP_CONFIG"; then
    pp_vernum=`$PHP_CONFIG --vernum 2>/dev/null`
  fi
  dnl 7.x uses zend_execute_ex (src/pp_hooks.c); 8.0 is not supported
  if test -z "$pp_vernum" || test "$pp_vernum" -lt 70000 || \
     { test "$pp_vernum" -ge 80000 && test "$pp_vernum" -lt 80100; }; then
    AC_MSG_ERROR([php-prometheus-extension needs PHP 7.0 to 7.4, or 8.1 or newer])
  fi
  AC_MSG_RESULT([yes])

  PHP_NEW_EXTENSION(php_prometheus,
    [src/php_prometheus.c src/pp_shm.c src/pp_names.c src/pp_hooks.c src/pp_runtime.c src/pp_http.c src/pp_scrape.c src/pp_conn.c src/pp_client.c src/pp_query.c src/pp_redis.c src/pp_queue.c src/pp_detect.c src/pp_log.c],
    $ext_shared,, [-DZEND_ENABLE_STATIC_TSRMLS_CACHE=1 -D_GNU_SOURCE -fvisibility=hidden -Wall -Wextra])
  PHP_ADD_BUILD_DIR([$ext_builddir/src])
  PHP_ADD_INCLUDE([$ext_srcdir/src])
fi
