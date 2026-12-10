--TEST--
Entrypoint exceptions: off with type unset, as in 1.2
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19864
php_prometheus.entrypoint_callers=
php_prometheus.entrypoints="job"
--FILE--
<?php
require __DIR__ . '/pp.inc';
function job() { throw new RuntimeException('no'); }
try { job(); } catch (RuntimeException $e) {}
$m = pp_scrape(19864);
var_dump(pp_ep_calls($m, 'job', 'exception'), str_contains($m, 'php_entrypoint_exceptions_total'));
?>
--EXPECT--
int(1)
bool(false)
