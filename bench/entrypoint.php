<?php
/* One "request" per iteration: a dispatcher calls a controller through a
   callable, and the controller makes 10 calls (bench/entrypoints.sh). */
function work(int $i) { static $n = 0; $n += $i; return $n; }
class Controller {
    public function index(int $i) { $s = 0; for ($k = 0; $k < 10; $k++) { $s += work($i + $k); } return $s; }
}
class Kernel {
    public function handleRaw(callable $c, int $i) { return $c($i); }
}

$iterations = (int) ($argv[1] ?? 100000);
$k = new Kernel;
$c = [new Controller, 'index'];
$t0 = hrtime(true);
for ($i = 0; $i < $iterations; $i++) {
    $k->handleRaw($c, $i);
}
$ns = hrtime(true) - $t0;
echo json_encode(['ns' => $ns]), "\n";
