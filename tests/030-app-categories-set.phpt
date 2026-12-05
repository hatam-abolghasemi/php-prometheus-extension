--TEST--
app_categories and app_constructors can be changed; name="other" is one series per category
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19830
php_prometheus.mode=inclusive
php_prometheus.app_categories=regex,json
php_prometheus.app_constructors=1
php_prometheus.include=never_matches
php_prometheus.categories="queue:publish*"
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Order { public $n; public function __construct() { $this->n = 1; } }
function publish_order() { static $n = 0; return ++$n; }
new Order();
preg_match('/a/', 'a');
json_encode([1]);
publish_order();
usleep(1);
$m = pp_scrape(19830);
/* include matches nothing: every observed call goes to name="other", per category */
var_dump(pp_value($m, 'php_function_calls_total{name="other",category="regex",status="ok"}') >= 1);
var_dump(pp_value($m, 'php_function_calls_total{name="other",category="json",status="ok"}'));
var_dump(pp_value($m, 'php_function_calls_total{name="other",category="queue",status="ok"}'));
/* Order::__construct (app_constructors=1) in the app's own category, "other" */
var_dump(pp_value($m, 'php_function_calls_total{name="other",category="other",status="ok"}') >= 1);
/* sleep is no longer in app_categories */
var_dump(pp_value($m, 'php_category_calls_total{category="sleep"}'));
var_dump(pp_value($m, 'php_prometheus_overflow_calls_total') >= 4);
?>
--EXPECT--
bool(true)
string(1) "1"
string(1) "1"
bool(true)
NULL
bool(true)
