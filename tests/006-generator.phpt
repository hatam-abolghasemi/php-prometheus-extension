--TEST--
Each resume of a generator is one observation
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19806
php_prometheus.mode=inclusive
--FILE--
<?php
require __DIR__ . '/pp.inc';
function gen() { yield 1; yield 2; yield 3; }
foreach (gen() as $v) {}
$m = pp_scrape(19806);
var_dump(pp_calls($m, 'gen'));
?>
--EXPECT--
int(4)
