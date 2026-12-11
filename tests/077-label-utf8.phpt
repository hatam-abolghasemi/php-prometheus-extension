--TEST--
Label values that aren't UTF-8 (a Latin-1 function name) are written with U+FFFD, so the scrape stays valid
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19888
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* not trivial, so opcache keeps the calls */
function café_résumé() { static $n = 0; return ++$n; }
function naÃ¯ve() { static $n = 0; return ++$n; }
café_résumé();
naÃ¯ve();
$m = pp_scrape(19888);
var_dump(preg_match('//u', $m) === 1);
var_dump(pp_calls($m, "caf\u{fffd}_r\u{fffd}sum\u{fffd}"));
var_dump(pp_calls($m, "na\u{ef}ve"));
?>
--EXPECT--
bool(true)
int(1)
int(1)
