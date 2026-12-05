--TEST--
Opt-in histograms for functions and categories; last_duration=0 drops the gauge
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19823
php_prometheus.mode=leaf
php_prometheus.duration_histogram=1
php_prometheus.category_histogram=1
php_prometheus.last_duration=0
php_prometheus.app_categories=db,cache,http,net,fs,proc,sleep,json
--FILE--
<?php
require __DIR__ . '/pp.inc';
json_encode([1]); json_encode([2]);
$m = pp_scrape(19823);
var_dump(pp_value($m, 'php_function_duration_seconds_histogram_bucket{name="json_encode",le="+Inf"}'));
var_dump(pp_value($m, 'php_category_duration_seconds_histogram_count{category="json"}'));
var_dump(pp_value($m, 'php_category_duration_seconds_total{category="json"}') > 0);
var_dump(str_contains($m, 'php_function_duration_seconds{'));
?>
--EXPECT--
string(1) "2"
string(1) "2"
bool(true)
bool(false)
