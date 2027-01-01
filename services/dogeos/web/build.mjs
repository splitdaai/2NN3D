// Assemble a separate web root. Leave the original Emscripten package untouched.
import { build } from 'esbuild';
import { copyFile, mkdir, readFile, writeFile } from 'node:fs/promises';
import { basename, dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));

export async function bundle({ gameFile, script, origin, clientId, outdir, fixture = false }) {
  const { id, name, chainId, webPath, pairPath, network, itemId } =
    JSON.parse(await readFile(gameFile, 'utf8'));
  if (itemId !== undefined && (typeof itemId !== 'string' || !/^[a-z][a-z0-9-]{0,31}$/.test(itemId)))
    throw new Error('Invalid optional item identifier');
  const game = { name, chainId, webPath, pairPath, network, itemId };
  if (!clientId || !origin?.startsWith('https://') || new URL(origin).origin !== origin) {
    throw new Error('Set DOGEOS_CLIENT_ID and a canonical HTTPS AUTH_ORIGIN');
  }
  if (!id || !name || !Number.isSafeInteger(chainId) || chainId <= 0 || chainId > 0xffffffff ||
      (network?.id ?? 6281971) !== chainId || webPath === pairPath ||
      !script?.endsWith('.js') || dirname(resolve(script)) === resolve(outdir)) {
    throw new Error('Provide game.json, the compiled game.js and a separate output directory');
  }
  const entry = basename(script, '.js');
  if (entry === 'app' || !/^[A-Za-z0-9_-]+$/.test(entry)) throw new Error('Invalid game filename');
  const config = { game, origin, clientId, script: '/' + entry + '.js' };
  const result = await build({
    entryPoints: { app: join(here, 'app.jsx') }, outdir,
    alias: { 'wallet-adapter': join(here, fixture ? 'tests/provider.jsx' : 'sdk.jsx') },
    define: { __GAME_CONFIG__: JSON.stringify(config), 'process.env.NODE_ENV': '"production"' },
    bundle: true, splitting: true, format: 'esm', target: 'es2022', jsx: 'automatic',
    loader: { '.svg': 'dataurl', '.png': 'dataurl', '.woff2': 'file' },
    minify: true, metafile: true,
  });
  const html = await readFile(join(here, 'page.html'), 'utf8');
  for (const page of [webPath, pairPath]) {
    if (typeof page !== 'string' || !/^\/(?!\/)[A-Za-z0-9_./-]*$/.test(page) ||
        page.split('/').some(part => part === '.' || part === '..') ||
        page.startsWith('/auth/') || /\.(js|css|wasm|data)$/.test(page)) {
      throw new Error('Invalid game or pairing path');
    }
    const file = join(outdir, page.endsWith('/') ? page + 'index.html' : page);
    await mkdir(dirname(file), { recursive: true });
    await writeFile(file, html);
  }
  for (const suffix of ['.js', '.wasm', '.data']) {
    const file = entry + suffix;
    try {
      await copyFile(join(dirname(script), file), join(outdir, file));
    } catch (error) {
      if (suffix !== '.data' || error.code !== 'ENOENT') throw error;
    }
  }
  return result.metafile;
}

if (import.meta.main) {
  const [gameFile, script, outdir = 'dist'] = process.argv.slice(2);
  if (!gameFile || !script) throw new Error('Usage: npm run build -- game.json game.js [dist]');
  await bundle({ gameFile, script, outdir, origin: process.env.AUTH_ORIGIN,
                 clientId: process.env.DOGEOS_CLIENT_ID });
}
