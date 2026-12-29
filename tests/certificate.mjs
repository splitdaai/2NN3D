// Private trust root for one loopback test. Never install it into the system.
import { execFileSync } from 'node:child_process';
import { readFile } from 'node:fs/promises';
import { join } from 'node:path';

export async function certificate(tmp, openssl, name, san) {
  const file = join(tmp, name + '.pem');
  const key = file + '.key';
  execFileSync(openssl, ['req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
    '-subj', '/CN=localhost', '-addext', 'subjectAltName=' + san,
    '-keyout', key, '-out', file], { stdio: 'ignore' });
  return { file, key: await readFile(key), cert: await readFile(file) };
}
