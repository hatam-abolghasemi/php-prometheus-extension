--TEST--
queries: SQL operations by operation, table (resource) and caller; prepared statements counted at execute with the shape read at prepare; never their values
--SKIPIF--
<?php if (!extension_loaded('pdo_sqlite')) die('skip pdo_sqlite not available'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.listen=127.0.0.1:19874
php_prometheus.queries=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
class Repo {
    private $db;
    public function __construct($db) { $this->db = $db; }
    public function setup() { $this->db->exec('CREATE TABLE "Orders" (id INTEGER, user_id INTEGER, total INTEGER)'); }
    public function add($i) { $s = $this->db->prepare('INSERT INTO `Orders` (id, user_id, total) VALUES (?, ?, ?)'); $s->execute([$i, 1, 10]); }
    public function open() {
        /* a comment first, a FROM in a subquery and in a string: the table is the outer FROM's */
        return $this->db->query("/* list */ SELECT o.id, (SELECT 1 FROM users u) AS n FROM main.Orders o WHERE note = 'from x'");
    }
    public function bump() { $s = $this->db->prepare('update Orders set total = total + 1 where id = ?'); for ($i = 0; $i < 3; $i++) { $s->execute([$i]); } }
    public function purge() { $this->db->exec("-- old ones\nDELETE FROM orders WHERE id > 100"); }
}
$db = new \PDO('sqlite::memory:');
$db->setAttribute(\PDO::ATTR_ERRMODE, \PDO::ERRMODE_EXCEPTION);
$r = new Repo($db);
$r->setup(); $r->add(1); $r->add(2);
try { $r->open(); } catch (\PDOException $e) {}   /* no users table: an exception */
$r->bump(); $r->purge();
$db->exec('DELETE FROM orders');                      /* top-level code: caller="" */
$m = \pp_scrape(19874);
$q = function ($op, $table, $caller, $st = 'ok') use ($m) {
    return \pp_value($m, "php_client_operations_total{type=\"pdo\",operation=\"$op\",resource=\"$table\",caller=\"$caller\",status=\"$st\"}");
};
var_dump($q('insert', 'orders', 'App\\\\Repo::add'));
var_dump($q('select', 'main.orders', 'App\\\\Repo::open', 'error'));
var_dump($q('update', 'orders', 'App\\\\Repo::bump'));
var_dump($q('delete', 'orders', 'App\\\\Repo::purge'), $q('delete', 'orders', ''));
var_dump($q('other', '', 'App\\\\Repo::setup'));
var_dump(\pp_value($m, 'php_client_operation_duration_seconds_total{operation="update",resource="orders"}') !== null);
/* no values anywhere: not the string, not the numbers */
var_dump(strpos($m, 'from x') === false && strpos($m, '> 100') === false);
?>
--EXPECT--
string(1) "2"
string(1) "1"
string(1) "3"
string(1) "1"
string(1) "1"
string(1) "1"
bool(true)
bool(true)
