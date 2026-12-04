<?php
/* tests' HTTP/1.1 server that keeps connections open: php keepalive.php <port> */
$srv = stream_socket_server('tcp://127.0.0.1:' . $argv[1]);
$conns = [];
$buf = [];
for (;;) {
    $r = array_merge([$srv], $conns);
    $w = $e = null;
    if (!stream_select($r, $w, $e, 5)) {
        exit; /* idle: the test is over */
    }
    foreach ($r as $s) {
        if ($s === $srv) {
            $c = stream_socket_accept($srv);
            $conns[(int) $c] = $c;
            $buf[(int) $c] = '';
            continue;
        }
        $d = fread($s, 8192);
        if ($d === '' || $d === false) {
            unset($conns[(int) $s], $buf[(int) $s]);
            fclose($s);
            continue;
        }
        $buf[(int) $s] .= $d;
        while (($p = strpos($buf[(int) $s], "\r\n\r\n")) !== false) {
            $buf[(int) $s] = substr($buf[(int) $s], $p + 4);
            fwrite($s, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
        }
    }
}
