--TEST--
entrypoint_callers or entrypoint_passthrough matching every function: one warning at startup, the setting is kept
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19852
php_prometheus.entrypoint_callers="Kernel::handleRaw,*"
php_prometheus.entrypoint_passthrough="*::*"
display_startup_errors=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Controller { public function index() { static $n = 0; return ++$n; } }
class Kernel { public function handleRaw($c) { return call_user_func_array($c, []); } }
(new Kernel)->handleRaw([new Controller, 'index']);
$m = pp_scrape(19852);
var_dump(pp_calls($m, 'Controller::index'));
?>
--EXPECTF--
%Aphp_prometheus.entrypoint_callers: "*" matches every function, so every function called through a callable counts; name the framework's dispatchers instead (presets: docs/entrypoints.md)%A
%Aphp_prometheus.entrypoint_passthrough: "*::*" matches every function, so every function called through a callable counts; name the framework's dispatchers instead (presets: docs/entrypoints.md)%A
int(1)
