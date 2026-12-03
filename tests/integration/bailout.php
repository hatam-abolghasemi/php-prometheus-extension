<?php
/* Requests that end in a bailout (fpm.sh): the worker must survive and serve
 * the next request normally. The attribute case is the one PHP 8.1.0 to 8.1.2
 * crashed on with any observer (php-src #81430); on PHP 7, "#[" starts a comment. */
function hog() { $a = []; while (true) { $a[] = str_repeat('x', 1 << 20); } }
function deep($n) { if ($n === 0) { exit(0); } deep($n - 1); }
function helper($s) { return strtoupper($s); }
switch ($_GET['kind'] ?? '') {
    case 'memory':
        hog();
    case 'exit':
        deep(50);
    case 'attribute':
        if (PHP_VERSION_ID >= 80000) {
            require __DIR__ . '/bailout-attribute.php';
        }
        break;
}
