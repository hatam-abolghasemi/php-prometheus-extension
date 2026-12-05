--TEST--
Built-in and user categories
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19813
php_prometheus.mode=leaf
php_prometheus.app_categories=db,cache,http,net,fs,proc,sleep,json
php_prometheus.categories="queue:publish*;db:my_query"
--FILE--
<?php
require __DIR__ . '/pp.inc';
function publish_order() { static $n = 0; return ++$n; }
function my_query() { static $n = 0; return ++$n; }
json_encode([1]); json_decode('[1]'); publish_order(); my_query(); my_query();
$m = pp_scrape(19813);
var_dump(pp_value($m, 'php_category_calls_total{category="json"}'));
var_dump(pp_value($m, 'php_category_calls_total{category="queue"}'));
var_dump(pp_value($m, 'php_category_calls_total{category="db"}'));
?>
--EXPECT--
string(1) "2"
string(1) "1"
string(1) "2"
