// A build cleans up after itself in the cache folder ("cache" in lyn.json), and never deletes a file of the app.   node tests/test_clear.mjs
// Every app here is made in a new folder below the temporary one.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { done, program, run, same } from './lib.mjs';

const TOP = fs.realpathSync(os.tmpdir()), BASE = fs.mkdtempSync(path.join(TOP, 'lyn-clear-'));
if (!BASE || BASE === TOP || !BASE.startsWith(TOP + path.sep) || fs.readdirSync(BASE).length) throw new Error(`not a new folder: ${BASE}`);
process.on('exit', () => fs.rmSync(BASE, { recursive: true, force: true }));

const HASH = '0123456789abcdef', EXT = process.platform === 'darwin' ? 'dylib' : 'so';
const INDEX = program('Index', '       01 PROPS PIC X(1).', '           RETURN ( <main><h1>Home</h1></main> ).');
/** Names that are nearly the ones lyncb gives */
const OWN = ['gen/01_init.js', 'gen/02_rates.cob', 'gen/00_Index.js', 'gen/notes.txt', 'bin/app_start.sh', 'bin/app_v3.txt', 'bin/run.sh', 'data/customers.csv'];
const hours = n => new Date(Date.now() - n * 3600000);
const write = (dir, files) => files.forEach(f => {
  fs.mkdirSync(path.dirname(path.join(dir, f)), { recursive: true });
  fs.writeFileSync(path.join(dir, f), `in ${f}\n`);
  fs.utimesSync(path.join(dir, f), hours(200), hours(200));
});
const there = (dir, files) => files.filter(f => fs.existsSync(path.join(dir, f)) && fs.readFileSync(path.join(dir, f), 'utf8') === `in ${f}\n`);
const shop = (name, cache) => {
  const dir = path.join(BASE, name);
  fs.mkdirSync(path.join(dir, 'ui/pages'), { recursive: true });
  fs.writeFileSync(path.join(dir, 'ui/pages/Index.lyncb'), INDEX);
  fs.writeFileSync(path.join(dir, 'lyn.json'), JSON.stringify({ name: 'Shop', sources: ['ui'], cache }));
  return dir;
};

for (const [name, cache, at] of [['itself', '.', '.'], ['shared', '../everyone', '../everyone'], ['away', path.join(BASE, 'elsewhere'), '../elsewhere']]) {
  const dir = shop(name, cache), folder = path.resolve(dir, at);
  write(folder, [...OWN, `bin/app_v3_${HASH}.${EXT}`]);
  const r = await run(['build', dir]);
  same([r.code, there(folder, OWN)], [0, OWN], `"cache": "${name}": a build deletes nothing of others: ${r.out}`);
  same(there(folder, [`bin/app_v3_${HASH}.${EXT}`]), [], `"cache": "${name}": an old build of lyncb goes`);
}
{
  const dir = shop('usual', '.lyn-cache'), folder = path.join(dir, '.lyn-cache');
  write(folder, ['gen/07_Gone.cob', 'gen/07_Gone.js', 'gen/notes.txt', `bin/app_v3_${HASH}.${EXT}`]);
  const r = await run(['build', dir]);
  same([r.code, fs.readdirSync(path.join(folder, 'gen')).sort(), fs.readdirSync(path.join(folder, 'bin')).length], [0, ['00_Index.cob', 'notes.txt'], 1], `.lyn-cache: what is left of a file that is gone goes: ${r.out}`);
}

done('Cache folder');
