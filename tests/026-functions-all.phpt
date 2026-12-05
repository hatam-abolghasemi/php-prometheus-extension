--TEST--
functions=all: every function, libraries and built-ins included, as in 0.0.4
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19826
php_prometheus.functions=all
php_prometheus.mode=leaf
--FILE--
<?php
require __DIR__ . '/pp.inc';
require __DIR__ . '/fixtures/vendor/acme/lib.php';

Acme\helper(10);
str_repeat('x', 3);
str_repeat('y', 3);
$m = pp_scrape(19826);
var_dump(pp_calls($m, 'Acme\\\\helper'), pp_calls($m, 'str_repeat'));
/* the default exclude list still applies */
strlen('abc');
var_dump(str_contains($m, 'name="strlen"'));
?>
--EXPECT--
int(1)
int(2)
bool(false)
