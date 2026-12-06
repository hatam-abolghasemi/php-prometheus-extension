--TEST--
new with arguments on a class without a constructor does not crash (the engine's nameless zend_pass_function), with both function hooks
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19863
php_prometheus.mode=inclusive
php_prometheus.function_hook=execute
; the JIT refuses a replaced zend_execute_ex with a startup warning
opcache.jit_buffer_size=0
--FILE--
<?php
require __DIR__ . '/pp.inc';
class NoCtor {}
/* the engine runs zend_pass_function, which has no name, to free the
 * arguments: resolving its name crashed every request that did this */
function make($i) { return new NoCtor($i, strlen('ab')); }
for ($i = 0; $i < 3; $i++) { make($i); }
$m = pp_scrape(19863);
var_dump(pp_calls($m, 'make'));
?>
--EXPECT--
int(3)
