<?php
/* N socket connects to a local listener, plus N curl transfers when curl is
 * loaded: what the connection hooks add per connect and per transfer. */
$n = (int) ($argv[1] ?? 20000);
$srv = stream_socket_server('tcp://127.0.0.1:0');
$addr = stream_socket_get_name($srv, false);
$t = hrtime(true);
for ($i = 0; $i < $n; $i++) {
    $c = stream_socket_client("tcp://$addr");
    $a = stream_socket_accept($srv);
    fclose($c);
    fclose($a);
}
$connect = hrtime(true) - $t;
echo json_encode(['connect_ns' => $connect]), "\n";
