--TEST--
exit() inside a function is recorded as abort
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19808
php_prometheus.mode=inclusive
--FILE--
<?php
require __DIR__ . '/pp.inc';
function leave() { exit(0); }
function caller() { leave(); }
register_shutdown_function(function () {
    $m = pp_scrape(19808);
    var_dump(pp_calls($m, 'leave', 'abort'), pp_calls($m, 'caller', 'abort'), pp_calls($m, 'caller', 'ok'));
});
caller();
?>
--EXPECT--
int(1)
int(1)
int(0)
