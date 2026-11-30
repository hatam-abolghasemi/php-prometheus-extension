<?php
/* Shared helpers: scrape this process group's own listener over HTTP. */
/* Waits until the port is listening, without connecting: a refused connection
 * raises a warning, which php_errors_total would count even under @. */
function pp_wait_listen(int $port): void
{
    $hex = sprintf(':%04X ', $port);
    for ($i = 0; $i < 150; $i++) {
        foreach (['/proc/net/tcp', '/proc/net/tcp6'] as $f) {
            $t = @file_get_contents($f);
            if ($t === false) {
                return; /* no /proc (macOS): fall back to retrying the connection */
            }
            foreach (explode("\n", $t) as $line) {
                $c = preg_split('/\s+/', trim($line));
                if (isset($c[3]) && $c[3] === '0A' && str_ends_with($c[1] . ' ', $hex)) {
                    return; /* 0A: LISTEN */
                }
            }
        }
        usleep(20000);
    }
}

function pp_scrape(int $port, string $path = '/metrics', array $headers = [], ?int &$status = null): string
{
    pp_wait_listen($port);
    $ctx = stream_context_create(['http' => ['ignore_errors' => true, 'header' => $headers, 'timeout' => 5]]);
    for ($i = 0; $i < 150; $i++) {
        $fp = @fopen("http://127.0.0.1:$port$path", 'r', false, $ctx);
        if ($fp !== false) {
            /* the status line from the stream's metadata: works on every PHP version */
            $status = (int) explode(' ', stream_get_meta_data($fp)['wrapper_data'][0])[1];
            $body = stream_get_contents($fp);
            fclose($fp);
            return $body;
        }
        usleep(20000); /* the listener binds right after startup */
    }
    return '';
}

function pp_value(string $text, string $series): ?string
{
    foreach (explode("\n", $text) as $line) {
        if (strncmp($line, $series . ' ', strlen($series) + 1) === 0) {
            return substr($line, strlen($series) + 1);
        }
    }
    return null;
}

function pp_calls(string $text, string $name, string $status = 'ok'): int
{
    return (int) pp_value($text, "php_function_calls_total{name=\"$name\",status=\"$status\"}");
}

/* needs php_prometheus.duration_histogram=1 */
function pp_count(string $text, string $name): int
{
    return (int) pp_value($text, "php_function_duration_seconds_histogram_count{name=\"$name\"}");
}

function pp_sum(string $text, string $name): float
{
    return (float) pp_value($text, "php_function_duration_seconds_total{name=\"$name\"}");
}
