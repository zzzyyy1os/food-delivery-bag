const clients = new Set();

function addClient(req, res, channel) {
  res.writeHead(200, {
    'Content-Type': 'text/event-stream; charset=utf-8',
    'Cache-Control': 'no-cache, no-transform',
    Connection: 'keep-alive',
    'X-Accel-Buffering': 'no',
  });
  res.write(': connected\n\n');
  res.write(`retry: 3000\n\n`);

  const client = { res, channel };
  clients.add(client);

  const timer = setInterval(() => {
    try {
      res.write(': ping\n\n');
    } catch {
      clearInterval(timer);
      clients.delete(client);
    }
  }, 25000);

  const cleanup = () => {
    clearInterval(timer);
    clients.delete(client);
  };
  req.on('close', cleanup);
  req.on('error', cleanup);
}

function broadcast(channel, event, data) {
  const payload = `event: ${event}\ndata: ${JSON.stringify(data)}\n\n`;
  for (const client of clients) {
    if (client.channel !== channel) continue;
    try {
      client.res.write(payload);
    } catch {
      clients.delete(client);
    }
  }
}

function count() {
  return clients.size;
}

module.exports = { addClient, broadcast, count };
