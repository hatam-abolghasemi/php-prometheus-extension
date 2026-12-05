--TEST--
functions=app: only app_categories' built-ins, no constructors of the app's own, and a category label on every function series
--SKIPIF--
<?php if (!extension_loaded('pdo_sqlite')) die('skip pdo_sqlite not available'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19829
php_prometheus.mode=inclusive
php_prometheus.app_constructors=0
php_prometheus.entrypoint_label_categories=
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Repo
{
    private $db;
    public function __construct() { $this->db = new PDO('sqlite::memory:'); }
    public function one(): int { return (int) $this->db->query('select 1')->fetchColumn(); }
}
$r = new Repo();
$r->one();
preg_match('/a/', 'a');
json_encode([1]);
$m = pp_scrape(19829);

echo "a constructor of the app's own is not observed; PDO's is (db)\n";
var_dump(pp_calls($m, 'Repo::__construct'), pp_calls($m, 'PDO::__construct'));
echo "regex and json are categories, but not in the default app_categories\n";
var_dump(pp_calls($m, 'preg_match'), pp_calls($m, 'json_encode'));
echo "every function series carries its category, in this order\n";
var_dump(str_contains($m, 'php_function_calls_total{name="PDO::query",category="db",status="ok"} 1'));
var_dump(str_contains($m, 'php_function_calls_total{name="Repo::one",category="other",status="ok"} 1'));
var_dump(str_contains($m, 'php_function_duration_seconds_total{name="Repo::one",category="other"} '));
?>
--EXPECT--
a constructor of the app's own is not observed; PDO's is (db)
int(0)
int(1)
regex and json are categories, but not in the default app_categories
int(0)
int(0)
every function series carries its category, in this order
bool(true)
bool(true)
bool(true)
