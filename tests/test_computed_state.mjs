// IS STATE that the PROCEDURE DIVISION works out from other state is computed: the same as a field without IS STATE.
// node tests/test_computed_state.mjs
import fs from 'node:fs';
import path from 'node:path';
import { app, ask, check, done, program, run, same, serve } from './lib.mjs';

const PORT = Number(process.env.LYN_TEST_PORT || 4990) + 20;
const BUTTON = '<button onClick={ADD 1 TO WS-COUNT}>{WS-COUNT}</button>';
const fields = (level, size) => `       01 WS-COUNT           PIC 9(4)    VALUE 0 IS STATE.
       01 WS-LEVEL           PIC ${level}.
       01 WS-SIZE            PIC ${size}.
       01 WS-I               BINARY-LONG VALUE 0.
       01 WS-Q               PIC X(20)   VALUE SPACES.`;
const T = ['X(8)    VALUE "low"', 'S9(3)V9 VALUE 1.5'];
const CASES = {
  Both: 'IF WS-COUNT > 2 MOVE "high" TO WS-LEVEL ELSE MOVE "low" TO WS-LEVEL END-IF',
  Keeps: 'IF WS-COUNT > 2 MOVE "high" TO WS-LEVEL END-IF',
  Chain: 'COMPUTE WS-SIZE = WS-COUNT / 2\n           IF WS-SIZE >= 1 MOVE "big" TO WS-LEVEL END-IF',
  Adds: 'MULTIPLY 2 BY WS-SIZE\n           ADD WS-COUNT TO WS-SIZE\n           SUBTRACT 1 FROM WS-SIZE',
  Evaluate: 'EVALUATE WS-COUNT WHEN 0 MOVE "none" TO WS-LEVEL WHEN OTHER STRING "n" WS-COUNT DELIMITED BY SIZE INTO WS-LEVEL END-EVALUATE',
  Performs: 'PERFORM WORK-IT-OUT',
  Server: 'CALL "LYN-QUERY-GET" USING "who" WS-Q\n           IF WS-Q = "boss" MOVE "SECRET" TO WS-LEVEL\n               IF WS-COUNT > 2 MOVE "HIDDEN" TO WS-LEVEL END-IF END-IF',
};
const PARAGRAPH = '\n       WORK-IT-OUT.\n           IF WS-COUNT > 2 MOVE "high" TO WS-LEVEL MOVE -1 TO WS-SIZE END-IF.';
// IS STATE on the fields that the body gives a value
const sets = (body, i) => new RegExp(`(TO|=|BY|FROM|INTO|COMPUTE) WS-${['LEVEL', 'SIZE'][i]}`).test(body + (body.includes('PERFORM') ? PARAGRAPH : ''));
const view = (name, body, state) => program(name, fields(...T.map((t, i) => sets(body, i) ? t + state : t)), `           CALL "LYN-QUERY-INT" USING "n" WS-I
           MOVE WS-I TO WS-COUNT
           ${body}
           RETURN ( <section><p>{WS-LEVEL}|{WS-SIZE}</p>${BUTTON}</section> ).${name.endsWith('Performs') ? PARAGRAPH : ''}`);
const files = {
  'src/pages/Fixed.lyncb': program('Fixed', fields(...T.map(t => `${t} IS STATE`)), `           MOVE "user" TO WS-LEVEL
           ADD 4 TO WS-SIZE
           MULTIPLY 2 BY WS-SIZE
           RETURN ( <section><p>{WS-LEVEL}|{WS-SIZE}</p>${BUTTON}</section> ).`),
};
for (const [name, body] of Object.entries(CASES)) {
  files[`src/pages/S${name}.lyncb`] = view(`S${name}`, body, ' IS STATE');
  files[`src/pages/P${name}.lyncb`] = view(`P${name}`, body, '');
}
const dir = app('computed', files);
const built = await run(['build', dir]);
check(built.code === 0, 'it compiles', built.out);
const gen = path.join(dir, '.lyn-cache/gen');
const js = name => fs.readFileSync(path.join(gen, fs.readdirSync(gen).find(f => f.endsWith(`_${name}.js`))), 'utf8');

// ---- The browser code is that of a field without IS STATE ----
for (const name of Object.keys(CASES)) {
  same(js(`S${name}`).replaceAll(`S${name}`, `P${name}`), js(`P${name}`), `${name}: the same browser code`);
  check(!/\$s\.WS_(LEVEL|SIZE)/.test(js(`S${name}`)), `${name}: the browser keeps no state of it`);
}

// ---- The page, and the browser code run in Node on what the page sends ----
const server = await serve(dir, PORT);
try {
  const at = async url => (await ask(server, url)).text;
  const bare = t => t.replace(/<!--.*?-->/g, '');
  const shown = t => bare(t).match(/<p>(.*?)<\/p>/)?.[1];
  const runtime = fs.readFileSync(new URL('../runtime/dist/cobol.js', import.meta.url), 'utf8');
  for (const [name, want] of Object.entries({
    Both: ['low|1.5', 'low|1.5', 'high|1.5'], Keeps: ['low|1.5', 'low|1.5', 'high|1.5'], Chain: ['low|0', 'big|1', 'big|1.5'], Performs: ['low|1.5', 'low|1.5', 'high|-1'],
    Adds: ['low|2', 'low|4', 'low|5'], Evaluate: ['none|1.5', 'n0002|1.5', 'n0003|1.5'],
  })) {
    const pages = [];
    for (const n of [0, 2, 3]) pages.push(await at(`/s${name.toLowerCase()}?n=${n}`));
    same(pages.map(shown), want, `${name}: the server draws the values`);
    const sent = JSON.parse(pages[0].match(/<script type="application\/json"[^>]*>([^]*?)<\/script>/)[1]);
    check(!('WS_LEVEL' in sent.state) && !('WS_SIZE' in sent.state), `${name}: not sent as state`, sent);
    let def;
    const window = { __lyn: { register: (_, d) => { def = d; } } };
    window.window = window;
    new Function('window', '__lyn', `${runtime};var __cob=window.__cob;${js(`S${name}`)}`)(window, window.__lyn);
    const state = { ...sent.state };
    const now = () => Object.values(def.texts).map(f => f(state, sent.props)).filter((_, i) => i < Object.keys(def.texts).length - 1).join('|');
    const seen = [now()];
    for (let i = 1; i <= 3; i++) { def.events[0].fn(state, sent.props, {}); if (i > 1) seen.push(now()); }
    // (what nothing changes isn't sent)
    same(seen, want.map(w => w.split('|').map((x, i) => sets(CASES[name], i) ? x : '').join('|')), `${name}: and the browser the same after events`);
  }
  same([shown(await at('/fixed')), /WS_LEVEL/.test(js('Fixed').replace(/texts:[^]*/, ''))], ['user|11', false], 'without other state the server works it out once');
  // ---- What only some may see ----
  const guest = await at('/sserver?n=3'), boss = await at('/sserver?n=1&who=boss');
  check(!/SECRET|HIDDEN/.test(guest) && shown(guest) === 'low|1.5', 'a guest gets nothing of it', shown(guest));
  same(shown(boss), 'SECRET|1.5', 'who may see it does');
  const unmapped = t => bare(t).replace(/\/\/# source.*\n/g, ''); // a source map names the file
  same(unmapped(guest).replaceAll('SServer', 'PServer'), unmapped(await at('/pserver?n=3')), 'the same page as with a field without IS STATE');
} finally { await server.stop(); }
done('Computed state');
