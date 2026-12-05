--TEST--
functions=app: a function named by include is tracked even inside exclude_paths
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19827
php_prometheus.include=acme\helper,mine
--FILE--
<?php
require __DIR__ . '/pp.inc';
require __DIR__ . '/fixtures/vendor/acme/lib.php';

function mine() { static $n = 0; return ++$n; }
function theirs() { static $n = 0; return ++$n; }
Acme\helper(10);
mine();
theirs();
$m = pp_scrape(19827);
var_dump(pp_calls($m, 'Acme\\\\helper'), pp_calls($m, 'mine'));
/* app code outside include goes to name="other", as before (with the
   categorized built-ins pp_scrape() calls) */
var_dump(pp_calls($m, 'theirs'), pp_calls($m, 'other') >= 1);
?>
--EXPECT--
int(1)
int(1)
int(0)
bool(true)
