--TEST--
Invalid settings warn at startup and fall back to defaults
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19818
php_prometheus.mode=fastest
php_prometheus.functions=some
php_prometheus.exclude_paths=*/vendor/*,*/this-pattern-is-longer-than-the-limit-of-one-hundred-and-twenty-seven-bytes-so-it-is-rejected-at-startup-with-a-warning-and-the-default-is-used-instead/*
php_prometheus.sample_rate=0
php_prometheus.buckets=1,0.5
php_prometheus.duration_histogram=1
display_startup_errors=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
$m = pp_scrape(19818);
var_dump(str_contains($m, 'mode="self"'), str_contains($m, 'le="0.00005"'));
?>
--EXPECTF--
%Aphp_prometheus.mode: invalid value "fastest", expected leaf, self or inclusive; using self%A
%Aphp_prometheus.functions: invalid value "some", expected app or all; using app%A
%Aphp_prometheus.sample_rate: invalid value "0", expected an integer from 1 to 1000000; using 1%A
%Aphp_prometheus.buckets: invalid value "1,0.5", expected 1 to 15 increasing values in seconds; using the default%A
%Aphp_prometheus.exclude_paths: more than 64 patterns or a pattern of 128 bytes or more; using the default%A
bool(true)
bool(true)
