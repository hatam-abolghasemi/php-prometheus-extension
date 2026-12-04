<?php
require __DIR__ . '/vendor/acme/lib.php';
/* Request-shaped workload: per iteration, one app function calling what
   framework code calls a lot (small string built-ins, a regex) and a library
   function under vendor/. Prints the time per iteration. */
function handle(int $i): int {
    $s = "App\\Controller\\Order$i";
    $n = (int) (strncmp($s, 'App', 3) === 0) + (int) (strpos($s, 'Order') !== false) + substr_count($s, '\\');
    $n += strlen(str_replace('\\', '/', $s)) + (int) preg_match('/Order\d+/', $s);
    return $n + strlen(acme_path("/srv/app/src/$s.php"));
}
$N = (int) ($argv[1] ?? 300000);
$t0 = hrtime(true);
for ($i = 0; $i < $N; $i++) { handle($i); }
echo json_encode(['ns_per_iter' => (hrtime(true) - $t0) / $N]), "\n";
