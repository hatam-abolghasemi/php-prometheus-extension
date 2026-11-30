--TEST--
Invalid settings warn at startup and fall back to defaults
--INI--
php_prometheus.listen=127.0.0.1:19818
php_prometheus.mode=fastest
php_prometheus.sample_rate=0
php_prometheus.buckets=1,0.5
php_prometheus.duration_histogram=1
display_startup_errors=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
$m = pp_scrape(19818);
var_dump(str_contains($m, 'mode="leaf"'), str_contains($m, 'le="0.00005"'));
?>
--EXPECTF--
%Aphp_prometheus.mode: invalid value "fastest", expected leaf, self or inclusive; using leaf%A
%Aphp_prometheus.sample_rate: invalid value "0", expected an integer from 1 to 1000000; using 1%A
%Aphp_prometheus.buckets: invalid value "1,0.5", expected 1 to 15 increasing values in seconds; using the default%A
bool(true)
bool(true)
