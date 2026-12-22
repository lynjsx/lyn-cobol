// Debugging: source maps while developing and none in production, serve --reuse and --debug, and the files of `lyncb new`
// for VS Code.   node tests/test_debug.mjs
import fs from 'node:fs';
import path from 'node:path';
import { ROOT, app, ask, check, done, program, run, same, serve } from './lib.mjs';

const PORT = Number(process.env.LYN_TEST_PORT || 4990) + 25, TMP = path.join(ROOT, 'build/tmp');

const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
/** [generated line, source line, source column], from 0 */
function decode(mappings) {
  const at = [0, 0, 0, 0], out = [];
  mappings.split(';').forEach((l, line) => {
    at[0] = 0;
    for (const s of l.split(',').filter(Boolean)) {
      let k = 0, v = 0, shift = 0;
      for (const c of s) { const d = B64.indexOf(c); v |= (d & 31) << shift; shift += 5; if (!(d & 32)) { at[k++] += v & 1 ? -(v >> 1) : v >> 1; v = shift = 0; } }
      out.push([line, at[2], at[3]]);
    }
  });
  return out;
}

const SOURCE = `       IDENTIFICATION DIVISION.
       PROGRAM-ID. Index.
       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-COUNT           PIC 9(4)    VALUE 0 IS STATE.
       01 WS-LEVEL           PIC X(8)    VALUE "low" IS STATE.
       01 WS-N               PIC 9(4)    VALUE 0.
       01 WS-SECRET          PIC X(20)   VALUE "ONLY IN THE FILE".
       PROCEDURE DIVISION.
           IF WS-COUNT > 2
               MOVE "high" TO WS-LEVEL
           END-IF
           RETURN (
               <p>ñ {WS-LEVEL}
                   <button onClick={PERFORM ADD-ONE}>{WS-COUNT}</button> ñ <i onClick={MOVE 5 TO WS-COUNT}>five</i><u onClick={MOVE 6 TO WS-COUNT}>six</u>
                   <button onClick={
                       MOVE 3 TO WS-N
                       PERFORM 2 TIMES
                           ADD 1 TO WS-N
                       END-PERFORM
                       IF WS-N > 4
                           MOVE WS-N TO WS-COUNT
                       END-IF
                   }>loop</button>
                   {WS-COUNT > 1 ? <b onClick={MOVE 1 TO WS-COUNT}>many</b> : null}
                   <Other />
               </p>
           ).
       ADD-ONE.
           ADD 1 TO WS-COUNT.
           IF WS-COUNT > 9
               MOVE 0 TO WS-COUNT
           END-IF.
       END PROGRAM Index.
`;
const dir = app('debug map', {
  'src/pages/Index.lyncb': SOURCE,
  'src/components/Other.lyncb': program('Other', '       01 WS-N PIC 9(4) VALUE 1 IS STATE.', '           RETURN ( <u onClick={ADD 1 TO WS-N}>{WS-N}</u> ).'),
});
const scripts = html => [...html.matchAll(/<script data-lyn-components>\n([^]*?)<\/script>/g)].map(m => m[1]);
const env = { LYN_ENV: 'production', APP_KEY: 'k'.repeat(40) };

let s = await serve(dir, PORT);
let dev;
try {
  dev = scripts((await ask(s, '/')).text);
  same(dev.length, 2, 'each component is a script of its own');
  const code = dev.find(c => c.includes('register("Index"')), lines = code.split('\n');
  check(/\/\/# sourceURL=lyn:\/\/\/\S+\/src\/pages\/Index\.lyncb\.Index\.js\n/.test(code), 'with a name of its own', code.slice(-300));
  const map = JSON.parse(Buffer.from(code.match(/sourceMappingURL=data:application\/json;base64,(\S+)/)[1], 'base64'));
  same(map.sources.map(u => fs.realpathSync(new URL(u))), [fs.realpathSync(path.join(dir, 'src/pages/Index.lyncb'))], 'the map names the file');
  check(!map.sourcesContent && !code.includes('ONLY IN THE FILE') && !JSON.stringify(map).includes('ONLY IN'), 'and has nothing of its text');
  const found = decode(map.mappings), text = SOURCE.split('\n');
  const of = (line, column) => found.filter(f => f[1] === line - 1 && (column === undefined || f[2] === column)).map(f => lines[f[0]]);
  for (const [line, want] of [[10, /^if\(/], [11, /^d\.WS_LEVEL=/], [17, /^t_WS_N=/], [18, /^for\(/], [19, /^t_WS_N=/], [21, /^if\(/], [22, /^\$s\.WS_COUNT=/], [25, /^\$s\.WS_COUNT=/], [30, /^\$s\.WS_COUNT=/], [31, /^if\(/], [32, /^\$s\.WS_COUNT=/]])
    check(of(line).length === 1 && want.test(of(line)[0]), `line ${line}: ${text[line - 1].trim()}`, of(line));
  for (const what of ['MOVE 5', 'MOVE 6']) check(of(15, text[14].indexOf(what)).length === 1, `two events on one line, and a column counts as JavaScript counts: ${what}`, of(15));
  const handlers = found.filter(f => ![10, 11, 13].includes(f[1] + 1)).map(f => lines[f[0]]);
  check(handlers.length > 10 && !handlers.some(l => /register|function|texts:|\bd\.|\}\)\(\)/.test(l)), 'no line of an event runs when the page loads', handlers);
  same(await run(['serve', dir, '--port', String(PORT), '--reuse']), { code: 0, out: `Already running at http://127.0.0.1:${PORT}\n` }, 'serve --reuse: this app is served there');
  const plain = await run(['serve', dir, '--port', String(PORT)]);
  check(plain.code === 1 && /already in use by another server.*--port/.test(plain.out) && !/Listening/.test(plain.out), 'without it the port is taken', plain.out);
  const other = await run(['serve', app('debug-other', { 'src/pages/Index.lyncb': SOURCE.replace('<Other />', '') }), '--port', String(PORT), '--reuse']);
  check(other.code === 1 && /already in use/.test(other.out), 'the server of another app is an error', other.out);
  const id = (await ask(s, '/_lyn/hmr')).headers['x-lyn-project'];
  check(/^[0-9a-f]{16}$/.test(id), 'the server tells its project without its folder', id);
} finally { await s.stop(); }

s = await serve(dir, PORT, { env });
try {
  const html = (await ask(s, '/')).text, live = scripts(html);
  check(!/sourceMap|sourceURL|\x01|\x02/.test(html) && live.length === 1, 'production has no source map', html.slice(-600));
  const bare = t => t.replace(/\/\/# .*\n/g, '').replace(/\s/g, '');
  same(bare(dev.join('')), bare(live[0]), 'and the same code');
  check(!(await ask(s, '/_lyn/hmr')).headers['x-lyn-project'], 'and tells no project');
  check((await run(['serve', dir, '--port', String(PORT), '--reuse'])).code === 1, '--reuse is for development');
} finally { await s.stop(); }

// ---- the debugger's server ----
const free = await serve(dir, PORT, { args: ['--reuse'] });
check(/^Listening on http/m.test(free.log), '--reuse starts the server when nobody has the port', free.log);
await free.stop();
const debug = await serve(dir, PORT, { args: ['--debug'] });
try {
  check((await ask(debug, '/')).text.includes('low'), 'serve --debug answers');
  const bin = path.join(dir, '.lyn-cache/bin'), all = fs.readdirSync(bin, { recursive: true }).map(f => path.join(bin, f)).filter(f => fs.statSync(f).isFile());
  check(all.some(f => fs.readFileSync(f).includes('Index.lyncb\0')) && !debug.log.includes('no breakpoints'), 'and what a debugger reads names the .lyncb file', [all, debug.log]);
} finally { await debug.stop(); }
same(debug.ended, 0, 'and ends when it is asked');

// ---- lyncb new: the files for VS Code ----
const made = path.join(TMP, 'debug-new');
fs.rmSync(made, { recursive: true, force: true });
check((await run(['new', made])).code === 0, 'lyncb new');
const read = f => JSON.parse(fs.readFileSync(path.join(made, '.vscode', f), 'utf8'));
const { configurations } = read('launch.json'), { tasks } = read('tasks.json');
same(read('settings.json')['debug.allowBreakpointsEverywhere'], true, 'breakpoints in .lyncb files');
same(configurations.map(c => c.name), ['Lyn: full stack (server + browser)', 'Lyn: server only', 'Lyn: browser only', 'Lyn: browser for full stack'], 'the options');
const port = JSON.parse(fs.readFileSync(path.join(made, 'lyn.json'), 'utf8')).port;
for (const c of configurations) {
  check(!c.preLaunchTask || tasks.some(t => t.label === c.preLaunchTask), `${c.name}: its task exists`);
  check(!c.serverReadyAction || configurations.some(x => x.name === c.serverReadyAction.name && x.type === 'chrome'), `${c.name}: its browser exists`);
  if (c.serverReadyAction) same(debug.log.match(new RegExp(c.serverReadyAction.pattern))?.[1], debug.base, 'the pattern finds the address');
  if (c.preLaunchTask === 'lyn serve') same(c.url, `http://127.0.0.1:${port}`, 'the browser opens the port of lyn.json');
}
const serving = tasks.find(t => t.label === 'lyn serve'), ends = new RegExp(serving.problemMatcher.background.endsPattern, 'm');
check(serving.isBackground && serving.command === 'lyncb serve --reuse', 'the task of the browser');
check(ends.test(free.log) && ends.test(`Already running at ${free.base}`), 'sees that the server is ready', free.log);
done('Debugging');
