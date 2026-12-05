--TEST--
Defaults: off until php_prometheus.enable = 1, everything else ready for a typical app
--INI--
php_prometheus.listen=127.0.0.1:19855
--FILE--
<?php
var_dump(extension_loaded('php_prometheus'));
// not enabled: no listener
$s = @fsockopen('127.0.0.1', 19855, $errno, $errstr, 0.5);
var_dump($s === false);
foreach (['enable', 'function_metrics', 'exclude_paths', 'entrypoint_callers', 'entrypoint_label_categories',
          'entrypoint_errors', 'entrypoint_connections', 'collect_cpu', 'app_constructors',
          'connection_lifetime', 'connections', 'max_functions', 'slot_idle_expiry'] as $k) {
    echo $k, '=', ini_get('php_prometheus.' . $k), "\n";
}
?>
--EXPECT--
bool(true)
bool(true)
enable=0
function_metrics=0
exclude_paths=*/vendor/*,*/var/cache/*
entrypoint_callers=Symfony\Component\HttpKernel\HttpKernel::handleRaw
entrypoint_label_categories=db,cache,http
entrypoint_errors=1
entrypoint_connections=1
collect_cpu=1
app_constructors=0
connection_lifetime=1
connections=1
max_functions=4096
slot_idle_expiry=300
