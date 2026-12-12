--TEST--
clients: SQL transactions (begin, commit, rollback, and the transaction's own span), failures as errors by SQLSTATE kind, also from a silent client's false, and the last-duration gauge
--SKIPIF--
<?php if (!extension_loaded('pdo_sqlite')) die('skip pdo_sqlite not available'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.listen=127.0.0.1:19891
php_prometheus.queries=1
php_prometheus.flush_interval=0
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
class Orders {
    public $db;
    public function add($id) { $this->db->prepare('INSERT INTO orders (id) VALUES (?)')->execute([$id]); }
    public function place() { $this->db->beginTransaction(); $this->add(10); usleep(30000); $this->db->commit(); }
    public function cancel() { $this->db->beginTransaction(); $this->add(11); $this->db->rollBack(); }
    public function twice() { try { $this->add(1); } catch (\PDOException $e) {} }
    public function quiet() {
        $this->db->setAttribute(\PDO::ATTR_ERRMODE, \PDO::ERRMODE_SILENT);
        $r = $this->db->exec('INSERT INTO orders (id) VALUES (1)');
        $this->db->setAttribute(\PDO::ATTR_ERRMODE, \PDO::ERRMODE_EXCEPTION);
        return $r;
    }
}
$o = new Orders;
$o->db = new \PDO('sqlite::memory:');
$o->db->setAttribute(\PDO::ATTR_ERRMODE, \PDO::ERRMODE_EXCEPTION);
$o->db->exec('CREATE TABLE orders (id INTEGER PRIMARY KEY)');
$o->add(1); $o->place(); $o->cancel(); $o->twice();
var_dump($o->quiet());
$m = \pp_scrape(19891);
$v = function ($metric, $labels) use ($m) { return \pp_total($m, "php_client_$metric{type=\"pdo\"," . $labels . '}'); };
var_dump($v('operations_total', 'operation="begin",caller="App\\\\Orders::place"'), $v('operations_total', 'operation="commit"'), $v('operations_total', 'operation="rollback"'));
var_dump($v('operations_total', 'operation="transaction",resource="commit",caller="App\\\\Orders::place",status="ok"'));
var_dump($v('operations_total', 'operation="transaction",resource="rollback",caller="App\\\\Orders::cancel"'));
var_dump($v('operation_duration_seconds_total', 'operation="transaction",resource="commit"') >= 0.03);
/* the gauge: the last transaction's span */
var_dump((float) \pp_value($m, 'php_client_operation_duration_seconds{type="pdo",operation="transaction",resource="commit"}') >= 0.03);
/* the duplicate key: thrown, then reported by false */
var_dump($v('operations_total', 'operation="insert",resource="orders",caller="App\\\\Orders::add",status="error"'));
var_dump($v('errors_total', 'operation="insert",caller="App\\\\Orders::add",error="constraint"'));
var_dump($v('errors_total', 'operation="insert",caller="App\\\\Orders::quiet",error="constraint"'));
var_dump($v('operations_total', 'status="error"') === $v('errors_total', ''));
?>
--EXPECT--
bool(false)
float(1)
float(1)
float(1)
float(1)
float(1)
bool(true)
bool(true)
float(1)
float(1)
float(1)
bool(true)
