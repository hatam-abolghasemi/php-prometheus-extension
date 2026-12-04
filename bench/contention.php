<?php
/* Contention between workers: N forked children (sharing the extension's
   block, as php-fpm workers do) call the same small application function in a
   loop. Prints the median ns per call over the children, as JSON. */
function hot_fn(int $i) { static $n = 0; $n += $i; return $n; }

$workers = (int) ($argv[1] ?? 2);
$iterations = (int) ($argv[2] ?? 1000000);
$pipes = [];
for ($w = 0; $w < $workers; $w++) {
    $pair = stream_socket_pair(STREAM_PF_UNIX, STREAM_SOCK_STREAM, STREAM_IPPROTO_IP);
    $pid = pcntl_fork();
    if ($pid === 0) {
        fclose($pair[0]);
        hot_fn(0); /* first call claims the slot: not timed */
        $t0 = hrtime(true);
        for ($i = 0; $i < $iterations; $i++) {
            hot_fn($i);
        }
        fwrite($pair[1], (string) (hrtime(true) - $t0));
        exit(0);
    }
    fclose($pair[1]);
    $pipes[] = $pair[0];
}
$per = [];
foreach ($pipes as $p) {
    $per[] = (int) stream_get_contents($p) / $iterations;
}
while (pcntl_wait($status) > 0) {
}
sort($per);
echo json_encode(['workers' => $workers, 'ns_per_call' => $per[intdiv(count($per), 2)]]), "\n";
