import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtemp, rm } from 'node:fs/promises';
import { connect, createServer as plain } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createServer } from 'node:tls';
import { certificate } from '../certificate.mjs';

const [, , client, echo, openssl] = process.argv;
const tmp = await mkdtemp(join(tmpdir(), 'nn3d-wss-'));
const host = '127.0.0.1';
const listener = spawn(echo, ['--serve', 'https://localhost']);

async function run(port, tls, scenario, ca = tls.file) {
  let connected = false, sentRequest = false, dropped = false;
  const proxy = scenario === 'quit' ? plain() : createServer({
    ...tls, ALPNProtocols: ['h2', 'http/1.1'],
  }, socket => {
    assert.notEqual(socket.alpnProtocol, 'h2');
    socket.once('data', () => { sentRequest = true; });
    const upstream = connect(port, host);
    socket.on('error', () => upstream.destroy());
    upstream.on('error', () => socket.destroy());
    socket.on('close', () => upstream.destroy());
    if (scenario === 'pressure') {
      upstream.once('data', () => {
        socket.pause();
        setTimeout(() => socket.write(Buffer.from([0x89, 0x00])), 250);
        setTimeout(() => socket.resume(), 750);
      });
    }
    if (scenario === 'drop') {
      // Drop the underlying connection after the HTTP response, without a close frame.
      upstream.once('data', () => socket.once('data', () => {
        dropped = true;
        socket.destroy();
      }));
    }
    socket.pipe(upstream).pipe(socket);
  });
  proxy.on('connection', socket => {
    connected = true;
    if (scenario === 'quit') socket.resume();
    socket.on('error', () => {});
  });
  proxy.listen(0, host);
  await once(proxy, 'listening');
  try {
    const child = spawn(client, [String(proxy.address().port), ca, scenario], {
      env: { ...process.env, NO_PROXY: '*', no_proxy: '*' },
      timeout: scenario === 'quit' ? 1500 : 10000, stdio: 'inherit',
    });
    const [code] = await once(child, 'close');
    assert.equal(code, 0, scenario);
    assert.ok(connected);
    assert.equal(dropped, scenario === 'drop');
    assert.equal(sentRequest, ['echo', 'drop', 'pressure'].includes(scenario));
  } finally {
    proxy.close();
  }
}

try {
  const port = Number((await once(listener.stdout, 'data'))[0].toString().trim());
  const valid = await certificate(tmp, openssl, 'site', 'IP:127.0.0.1');
  const wrong = await certificate(tmp, openssl, 'other', 'DNS:localhost');
  await run(port, valid, 'echo');
  await run(port, valid, 'refuse', '');
  await run(port, { ...valid, minVersion: 'TLSv1', maxVersion: 'TLSv1.1',
                    ciphers: 'DEFAULT@SECLEVEL=0' }, 'refuse');
  await run(port, wrong, 'refuse');
  await run(port, valid, 'drop');
  await run(port, valid, 'quit');
  await run(port, valid, 'pressure');
} finally {
  listener.kill();
  await rm(tmp, { recursive: true, force: true });
}
