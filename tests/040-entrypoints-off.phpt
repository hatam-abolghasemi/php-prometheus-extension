--TEST--
Without entrypoint_callers there are no php_entrypoint_* series; an unknown label category warns once
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.entrypoint_callers=
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19840
php_prometheus.entrypoint_label_categories=db,nonsense
php_prometheus.entrypoint_passthrough="*::callAction"
display_startup_errors=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
function work() { static $n = 0; return ++$n; }
work();
$m = pp_scrape(19840);
var_dump(strpos($m, 'php_entrypoint') === false, pp_calls($m, 'work'));
?>
--EXPECTF--
%Aphp_prometheus.entrypoint_label_categories: "nonsense" is not a category; no entrypoint label%A
bool(true)
int(1)
