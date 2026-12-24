// Line coverage of the C library, from the counts a COVERAGE=1 build wrote while the tests ran (make coverage).
// node tools/coverage.mjs [--min-library N] [--min-devtools N] [--list]
//   --min-library   fail when the whole library (src/c/*.c) covers less than N % of its lines
//   --min-devtools  the same for Studio, the Admin Console and the project's settings and layout (DEVTOOLS below)
//   --list          print the lines of DEVTOOLS that no test ran
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
// Studio, the Admin Console, and the project's lyn.json and folders
const DEVTOOLS = ['lyn_activity.c', 'lyn_admin.c', 'lyn_admin_rbac.c', 'lyn_studio.c', 'lyn_studio_ui.c', 'lyn_devtools.c', 'lyn_profiler.c', 'lyn_project.c'];

const args = process.argv.slice(2);
const option = name => { const i = args.indexOf(name); return i >= 0 ? Number(args[i + 1]) : null; };

const files = fs.readdirSync(path.join(ROOT, 'src/c')).filter(f => f.endsWith('.c')).sort();
const result = {};
for (const f of files) {
  const lines = fs.readFileSync(path.join(ROOT, 'src/c', f), 'utf8').split('\n');
  // -t: the annotated source on stdout, nothing written. A file that no test ran has no counts: gcov then marks
  // every line of it as not run, from the notes the build wrote. The section of src/c/<f> only (not of headers)
  const report = execFileSync('gcov', ['-t', '-o', 'build/obj', `src/c/${f}`], { cwd: ROOT, stdio: ['ignore', 'pipe', 'ignore'], maxBuffer: 256 << 20 }).toString();
  const missed = [];
  let total = 0, mine = false;
  for (const row of report.split('\n')) {
    const m = /^\s*([^:]+):\s*(\d+):(.*)$/.exec(row);
    if (!m) continue;
    if (m[2] === '0') { if (m[3].startsWith('Source:')) mine = m[3].slice(7).replace(/^\.\//, '') === `src/c/${f}`; continue; }
    const count = m[1].trim();
    if (!mine || count === '-') continue;
    total++;
    if (count === '#####' || count === '=====') missed.push(Number(m[2]));
  }
  result[f] = { total, missed, lines };
}

const sum = names => names.reduce((a, f) => ({ total: a.total + result[f].total, covered: a.covered + result[f].total - result[f].missed.length }), { total: 0, covered: 0 });
const pct = s => (s.total ? (100 * s.covered) / s.total : 0);
const show = n => n.toFixed(2).padStart(6);

console.log('file                      lines  covered');
for (const f of files) {
  const r = result[f];
  console.log(`${f.padEnd(24)} ${String(r.total).padStart(6)}  ${show(100 * (r.total - r.missed.length) / (r.total || 1))} %${DEVTOOLS.includes(f) ? '   *' : ''}`);
}
const library = sum(files), devtools = sum(DEVTOOLS.filter(f => result[f]));
console.log(`\nlibrary:   ${show(pct(library))} % of ${library.total} lines`);
console.log(`devtools:  ${show(pct(devtools))} % of ${devtools.total} lines (* above)`);

if (args.includes('--list'))
  for (const f of DEVTOOLS) {
    const r = result[f];
    if (!r || !r.missed.length) continue;
    console.log(`\n${f}: ${r.missed.length} lines not run`);
    for (const n of r.missed) console.log(`  ${String(n).padStart(5)}  ${r.lines[n - 1].trim().slice(0, 110)}`);
  }

let failed = false;
for (const [name, s, min] of [['library', library, option('--min-library')], ['devtools', devtools, option('--min-devtools')]]) {
  if (min === null) continue;
  if (pct(s) < min) { console.log(`FAIL: ${name} coverage ${pct(s).toFixed(2)} % is under ${min} %`); failed = true; }
}
process.exitCode = failed ? 1 : 0;
