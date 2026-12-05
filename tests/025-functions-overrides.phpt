--TEST--
functions=app: a user category brings a library function back; exclude_paths can be changed
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19825
php_prometheus.categories=acme:acme\client::*
php_prometheus.exclude_paths=*/fixtures/vendor/acme/other.php
--FILE--
<?php
require __DIR__ . '/pp.inc';
require __DIR__ . '/fixtures/vendor/acme/lib.php';

(new Acme\Client())->send('a');
(new Acme\Client())->send('b');
Acme\helper(10);
$m = pp_scrape(19825);
/* named by a user category: tracked although it is in vendor/ */
var_dump(pp_calls($m, 'Acme\\\\Client::send'));
var_dump(pp_value($m, 'php_category_calls_total{category="acme"}'));
/* exclude_paths no longer matches lib.php: tracked as app code */
var_dump(pp_calls($m, 'Acme\\\\helper'));
?>
--EXPECT--
int(2)
string(1) "2"
int(1)
