--TEST--
function_hook = execute: a recursion that would use up the C stack ends as a PHP fatal error, not a crash, and shutdown functions still run
--SKIPIF--
<?php if (PHP_VERSION_ID >= 80300) die('skip PHP 8.3 checks the stack itself'); if (PHP_OS !== 'Linux') die('skip Linux only'); if (getenv('SKIP_ASAN')) die('skip needs more stack'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.listen=
php_prometheus.function_hook=execute
memory_limit=2G
; the JIT refuses a replaced zend_execute_ex with a startup warning
opcache.jit_buffer_size=0
--FILE--
<?php
class A { function f($n) { return $n ? $this->f($n - 1) + 1 : 0; } }
echo (new A)->f(5000), "\n";
register_shutdown_function(function () { echo "shutdown ", (new A)->f(5000), "\n"; });
(new A)->f(10000000);
?>
--EXPECTF--
5000
%AFatal error: Maximum call stack size reached: with php_prometheus on this PHP version, each nested call uses the C stack (ulimit -s). Infinite recursion? in %s on line %d
%Ashutdown 5000
