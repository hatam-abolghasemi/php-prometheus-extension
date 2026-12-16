--TEST--
More invalid settings: each warns once at startup and falls back to its default
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19834
php_prometheus.function_hook=sideways
php_prometheus.max_functions=0
php_prometheus.max_stack=-1
php_prometheus.exclude=strlen,,count
php_prometheus.cpu_min_duration=1ms
php_prometheus.flush_interval=5
php_prometheus.function_categories=db,nosuch
php_prometheus.linger_until_scraped=maybe
display_startup_errors=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* a side effect: opcache's optimizer (7.1+) drops a call to a function that
 * only returns a constant when the result is unused */
function work() { static $n = 0; return ++$n; }
work();
$m = pp_scrape(19834);
/* flush_interval falls back to 1000: work()'s call is held until the request ends */
var_dump(pp_value($m, 'php_prometheus_max_functions'), pp_calls($m, 'work'));
var_dump((bool) preg_match('/function_hook="(observer|execute)"/', $m));
?>
--EXPECTF--
%Aphp_prometheus.max_functions: invalid value "0", expected an integer from 64 to 16384; using 4096%A
%Aphp_prometheus.max_stack: invalid value "-1", expected an integer from 64 to 8192; using 512%A
%Aphp_prometheus.cpu_min_duration: invalid value "1ms", expected seconds (0 measures every timed call); using 0.001%A
%Aphp_prometheus.flush_interval: invalid value "5", expected 0, or milliseconds from 10 to 60000; using 1000%A
%Aphp_prometheus.function_categories: invalid value "db,nosuch", expected "all" or a comma-separated list of categories; using "all"%A
%Aphp_prometheus.linger_until_scraped: invalid value "maybe", expected a boolean; using 0%A
%Aphp_prometheus.function_hook: invalid value "sideways", expected auto, observer or execute; using auto%A
string(4) "4096"
int(0)
bool(true)
