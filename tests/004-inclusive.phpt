--TEST--
Inclusive mode records every call with its full duration
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19804
php_prometheus.mode=inclusive
--FILE--
<?php
require __DIR__ . '/pp.inc';
function outer() { usleep(100000); }
outer();
$m = pp_scrape(19804);
var_dump(pp_calls($m, 'outer'), pp_sum($m, 'outer') >= 0.1, pp_calls($m, 'usleep'));
?>
--EXPECT--
int(1)
bool(true)
int(1)
