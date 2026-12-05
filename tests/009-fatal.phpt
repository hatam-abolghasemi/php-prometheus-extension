--TEST--
A fatal error inside a function is recorded as abort for every open frame
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19809
php_prometheus.mode=inclusive
memory_limit=16M
display_errors=0
--FILE--
<?php
require __DIR__ . '/pp.inc';
function hog() { $a = []; while (true) { $a[] = str_repeat('x', 1 << 20); } }
function caller() { hog(); }
register_shutdown_function(function () {
    ini_set('memory_limit', '-1');
    $m = pp_scrape(19809);
    var_dump(pp_calls($m, 'caller', 'abort'), pp_calls($m, 'hog', 'abort'));
    var_dump(pp_value($m, 'php_errors_total{level="error"}'));
});
caller();
?>
--EXPECT--
int(1)
int(1)
string(1) "1"
