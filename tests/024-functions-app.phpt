--TEST--
functions=app (default): the app's own functions and categorized built-ins, not libraries or other built-ins
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19824
--FILE--
<?php
require __DIR__ . '/pp.inc';
require __DIR__ . '/fixtures/vendor/acme/lib.php';

function mine(): int { return Acme\helper(200000); }
function send(): string { return (new Acme\Client())->send(str_repeat('x', 10)); }

for ($i = 0; $i < 3; $i++) { mine(); send(); }
Acme\each([3, 1, 2], function ($x) { return $x * 2; });
exec('true');

$m = pp_scrape(19824);
echo "app functions\n";
var_dump(pp_calls($m, 'mine'), pp_calls($m, 'send'));
var_dump(preg_match('/\{closure\}@[^"]*024-functions-app\.php:\d+",category="other",status="ok"\} 3/', $m) === 1);
echo "built-ins in app_categories, not the others (json)\n";
var_dump(pp_calls($m, 'json_encode'), pp_calls($m, 'exec'));
var_dump(pp_value($m, 'php_category_calls_total{category="proc"}'));
echo "libraries and other built-ins\n";
var_dump(str_contains($m, 'Acme\\'), str_contains($m, 'vendor/acme'));
var_dump(pp_calls($m, 'str_repeat'), pp_calls($m, 'usort'));
echo "self: mine() includes the library time it caused\n";
var_dump(pp_sum($m, 'mine') > 0);
?>
--EXPECT--
app functions
int(3)
int(3)
bool(true)
built-ins in app_categories, not the others (json)
int(0)
int(1)
string(1) "1"
libraries and other built-ins
bool(false)
bool(false)
int(0)
int(0)
self: mine() includes the library time it caused
bool(true)
