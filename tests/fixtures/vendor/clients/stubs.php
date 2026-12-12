<?php
/*
 * Stand-ins for Predis and php-amqplib: the classes and methods the extension
 * recognizes, with the properties it reads, and nothing else. Under vendor/,
 * like the real libraries, so they are not observed as the app's functions.
 * No server: RabbitMQ is an array of queues, Redis an array of keys.
 */
namespace Predis\Connection {
    class Parameters {
        protected $parameters;
        public function __construct(array $p) { $this->parameters = $p + ['scheme' => 'tcp', 'host' => '127.0.0.1', 'port' => 6379]; }
    }
    class StreamConnection {
        protected $parameters;
        public function __construct(Parameters $p) { $this->parameters = $p; }
    }
}
namespace Predis\Response {
    class ServerException extends \Exception {}
}
namespace Predis\Connection {
    class ConnectionException extends \Exception {}
}
namespace Predis {
    class Client {
        private $connection;
        private $data = [];
        public function __construct(array $p = []) { $this->connection = new Connection\StreamConnection(new Connection\Parameters($p)); }
        public function __call($commandID, $arguments)
        {
            if (empty($GLOBALS["pp_bench"])) { usleep(1000); }
            switch (strtolower($commandID)) {
                case 'set': $this->data[$arguments[0]] = $arguments[1]; return 'OK';
                case 'get': return isset($this->data[$arguments[0]]) ? $this->data[$arguments[0]] : null;
                case 'hgetall': return [];
                case 'select': return 'OK';
                case 'lpush': throw new Response\ServerException('WRONGTYPE Operation against a key holding the wrong kind of value');
                case 'ping': throw new Connection\ConnectionException('Connection refused [tcp://127.0.0.1:6379]');
            }
            return null;
        }
        public function pipeline($cb) { $p = new Pipeline\Pipeline($this); return $p->execute($cb); }
    }
}
namespace Predis\Pipeline {
    class Pipeline {
        private $client;
        public function __construct($client) { $this->client = $client; }
        public function execute($cb = null) { usleep(500); return []; }
    }
}

namespace PhpAmqpLib\Wire\IO {
    class StreamIO {
        protected $host = 'rabbit.test';
        protected $port = 5673;
    }
}
namespace PhpAmqpLib\Connection {
    class AMQPStreamConnection {
        protected $io;
        public function __construct() { $this->io = new \PhpAmqpLib\Wire\IO\StreamIO(); }
        public function channel() { return new \PhpAmqpLib\Channel\AMQPChannel($this); }
    }
}
namespace PhpAmqpLib\Message {
    class AMQPMessage {
        public $body;
        private $deliveryTag;
        private $consumerTag;
        private $redelivered;
        public function __construct($body = '') { $this->body = $body; }
        public function setDeliveryInfo($tag, $redelivered) { $this->deliveryTag = $tag; $this->redelivered = $redelivered; return $this; }
        public function setConsumerTag($t) { $this->consumerTag = $t; return $this; }
        public function getDeliveryTag() { return $this->deliveryTag; }
    }
}
namespace PhpAmqpLib\Channel {
    use PhpAmqpLib\Message\AMQPMessage;

    class AMQPChannel {
        protected $connection;
        private $queues = [];
        private $out = [];
        private $tag = 0;
        private $consumers = [];
        public function __construct($c) { $this->connection = $c; }
        public function queue_declare($queue = '') { $this->queues[$queue] = isset($this->queues[$queue]) ? $this->queues[$queue] : []; return [$queue, 0, 0]; }
        public function basic_publish($msg, $exchange = '', $routing_key = '') { $this->queues[$routing_key][] = [$msg->body, false]; }
        public function basic_get($queue = '', $no_ack = false)
        {
            if (empty($this->queues[$queue])) {
                return null;
            }
            list($body, $again) = array_shift($this->queues[$queue]);
            $m = (new AMQPMessage($body))->setDeliveryInfo(++$this->tag, $again);
            $this->out[$this->tag] = [$queue, $body];
            return $m;
        }
        public function basic_ack($delivery_tag, $multiple = false) { unset($this->out[$delivery_tag]); }
        public function basic_nack($delivery_tag, $multiple = false, $requeue = false)
        {
            list($q, $body) = $this->out[$delivery_tag];
            unset($this->out[$delivery_tag]);
            if ($requeue) {
                $this->queues[$q][] = [$body, true];
            }
        }
        public function basic_consume($queue = '', $consumer_tag = '', $no_local = false, $no_ack = false, $exclusive = false, $nowait = false, $callback = null)
        {
            $t = 'amq.ctag-' . count($this->consumers);
            $this->consumers[$t] = [$queue, $callback];
            return $t;
        }
        public function wait()
        {
            foreach ($this->consumers as $t => list($q, $cb)) {
                while (!empty($this->queues[$q])) {
                    list($body, $again) = array_shift($this->queues[$q]);
                    $this->out[++$this->tag] = [$q, $body];
                    $this->basic_deliver(null, (new AMQPMessage($body))->setDeliveryInfo($this->tag, $again)->setConsumerTag($t));
                }
            }
        }
        protected function basic_deliver($reader, AMQPMessage $message) { $c = $this->consumers[$this->consumerOf($message)]; call_user_func($c[1], $message); }
        private function consumerOf($m) { foreach ($this->consumers as $t => $c) { return $t; } }
    }
}
