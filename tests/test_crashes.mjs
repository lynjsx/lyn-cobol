// A program that ends its worker again and again: the site goes on answering.   node tests/test_crashes.mjs
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import { app, ask, check, done, program, run, same, serve, sleep, ports } from './lib.mjs';

const PORT = await ports();
const none = '       01 WS-N               BINARY-DOUBLE VALUE 0.';
const table = `${none}\n       01 WS-TABLE.\n          05 WS-CELL         PIC X OCCURS 5.\n       01 WS-I               BINARY-LONG VALUE 99999.`;
const files = {
  'ui/pages/Index.lyncb': program('Index', none, '           RETURN ( <p>all is well</p> ).'),
  'ui/pages/crash.lyncb': program('Crash', table, '           MOVE "x" TO WS-CELL(WS-I)\n           RETURN ( <p>{WS-N}</p> ).'),
  'ui/pages/late.lyncb': program('Late', table, '           CALL "CBL_GC_NANOSLEEP" USING "700000000"\n           MOVE "x" TO WS-CELL(WS-I)\n           RETURN ( <p>{WS-N}</p> ).'),
  'ui/api.lyncb': [
    // goes wrong at the start while there is a row in "trouble"
    program('START-UP', table, `           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS trouble (n INTEGER); CREATE TABLE IF NOT EXISTS ran (n INTEGER);"
           CALL "LYN-DB-SCALAR-INT" USING "SELECT COUNT(*) FROM trouble" "[]" WS-N
           IF WS-N > 0
               MOVE "x" TO WS-CELL(WS-I)
           END-IF
           GOBACK.`, '*> @Init\n'),
    program('add-jobs', `${none}\n       01 WS-K               BINARY-LONG VALUE 0.`, `           PERFORM VARYING WS-K FROM 1 BY 1 UNTIL WS-K > 6
               CALL "LYN-QUEUE-PUSH" USING "bad" "[]" WS-N
           END-PERFORM
           CALL "LYN-QUEUE-PUSH" USING "good" "[]" WS-N
           CALL "LYN-RES-JSON" USING "{}"
           GOBACK.`, '*> @Endpoint(GET, "/jobs")\n'),
    program('bad-job', table, '           MOVE "x" TO WS-CELL(WS-I)\n           GOBACK.', '*> @Job("bad")\n'),
    program('good-job', none, '           CALL "LYN-DB-EXEC" USING "INSERT INTO ran (n) VALUES (1)" "[]"\n           GOBACK.', '*> @Job("good")\n'),
  ].join('\n'),
};
const dir = app('crashes', files);
const sql = async q => (await run(['-batch', path.join(dir, 'data/app.sqlite'), '.timeout 5000', q], { bin: 'sqlite3' })).out.trim();
const ends = s => (s.log.match(/the worker ended/g) || []).length;
const get = async (s, url, options) => { const t = Date.now(), r = await ask(s, url, options).catch(e => ({ status: e.code || e.message, headers: {}, text: '' })); return { ...r, ms: Date.now() - t }; };
const until = async (what, ok, ms = 20000) => { const end = Date.now() + ms; while (Date.now() < end) { if (await ok()) return true; await sleep(50); } return false; };

/** A request that takes 250 ms to send: the status that came back, or the error that took it away */
const slowly = port => new Promise(over => {
  const c = net.connect({ port, host: '127.0.0.1', allowHalfOpen: true });
  let out = '', bad = '', n = 0;
  c.on('connect', () => {
    c.write('POST / HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: 80000\r\n\r\n');
    const t = setInterval(() => { if (bad || ++n > 10) { clearInterval(t); c.end(); } else c.write('x'.repeat(8000)); }, 25);
  });
  c.on('data', d => { out += d; });
  c.on('error', e => { bad = e.code; });
  c.on('close', () => over(bad || Number(out.match(/^HTTP\/1\.1 (\d+)/)?.[1] || 0)));
});
/** One of them every 30 ms until ok(); how many had which end */
const slow_ones = async (port, ok) => { const all = []; for (const end = Date.now() + 15000; Date.now() < end && !ok(); await sleep(30)) all.push(slowly(port)); const n = {}; for (const r of await Promise.all(all)) n[r] = (n[r] || 0) + 1; return n; };

for (const production of [true, false]) {
  const mode = production ? 'production' : 'development';
  await sql('DROP TABLE IF EXISTS trouble').catch(() => {});
  const s = await serve(dir, PORT, { env: production ? { LYN_ENV: 'production', APP_KEY: 'a'.repeat(64) } : {} });
  try {
    // the same page again and again, also as the first thing that a new worker does
    const slow = [], from = Date.now();
    for (let i = 0; i < 12; i++) {
      const bad = await get(s, '/crash');
      if (bad.status !== 500) slow.push(['/crash', bad.status, bad.ms]);
      if (i % 3 === 0) continue;
      const good = await get(s, '/');
      if (good.status !== 200 || good.ms > 3000) slow.push(['/', good.status, good.ms]);
    }
    same(slow, [], `${mode}: a page that ends its worker twelve times: every visitor gets an answer at once`);
    check(Date.now() - from < 20000, `${mode}: and nobody waits longer each time`, `${Date.now() - from} ms`);
    await until('', () => ends(s) === 12);
    same(ends(s), 12, `${mode}: one new worker for each`);
    await sleep(700);
    same([ends(s), (await get(s, '/')).status], [12, 200], `${mode}: and none without a reason`);

    // who is still sending when the worker ends keeps the answer too
    const before_it = ends(s), last_one = get(s, '/late');
    await sleep(100);
    const sent = await slow_ones(PORT, () => ends(s) > before_it);
    same([(await last_one).status, sent[503] > 0, Object.keys(sent).filter(k => !/^\d+$/.test(k) || k === '0')], [500, true, []], `${mode}: visitors who are still sending when a worker ends`);
    check(await until('', async () => (await get(s, '/')).status === 200), `${mode}: and they are served again`);

    // several at once ask for that page without a pause: the others are served, or read that they should come back, but never wait
    const other = {}, end = Date.now() + 3000;
    let worst = 0;
    await Promise.all([...[1, 2].map(async () => { while (Date.now() < end) await get(s, '/crash'); }), ...[1, 2, 3].map(async () => {
      while (Date.now() < end) { const r = await get(s, '/'); worst = Math.max(worst, r.ms); const k = r.status === 503 && r.headers['retry-after'] !== '1' ? 'no Retry-After' : r.status; other[k] = (other[k] || 0) + 1; await sleep(10); }
    })]);
    const cut = Object.entries(other).reduce((n, [k, v]) => n + (k === '200' || k === '503' ? 0 : v), 0);
    const answered = (other[200] || 0) + (other[503] || 0); // (how many of them 200 depends on who comes first after each start)
    check(answered > 10 && cut <= Math.max(1, answered / 50) && worst < 3000, `${mode}: while others ask for it all the time, visitors get an answer`, `${JSON.stringify(other)}, ${worst} ms`);
    check(await until('', async () => (await get(s, '/')).status === 200), `${mode}: and afterwards all is well`);

    // jobs that end their worker wait longer each time, the site doesn't
    same((await get(s, '/jobs')).status, 200, `${mode}: jobs are queued`);
    const before = ends(s), odd = [];
    let asked = 0;
    for (const end = Date.now() + 6000; Date.now() < end; asked++) { const r = await get(s, '/'); if (![200, 503].includes(r.status) || r.ms > 3000) odd.push([r.status, r.ms]); await sleep(50); }
    // (a job ends the process that serves: a visitor whom it has taken on in that very moment is cut off, once at most)
    const gone = odd.filter(([status, ms]) => !/^\d+$/.test(status) && ms <= 3000);
    check(gone.length <= 1 && gone.length === odd.length, `${mode}: the site answers while jobs end one worker after the other`, JSON.stringify(odd));
    const n = ends(s) - before;
    check(asked > 20 && n >= 2 && n <= 4, `${mode}: the jobs wait 1, 2, 4 seconds`, `${n} in 6 s\n${s.log.slice(-900)}`);
    check(/starting another one; jobs and scheduled programs wait 2 s/.test(s.log), `${mode}: the terminal says so`, s.log.slice(-900));
    await sql('DELETE FROM lyn_jobs');

    // an app that goes wrong while it starts: not started without end, and visitors are told
    await sql('INSERT INTO trouble VALUES (1)');
    const had = ends(s);
    await get(s, '/crash');
    check(await until('', () => ends(s) >= had + 2), `${mode}: the next worker doesn't start`, s.log.slice(-900));
    await sleep(150);
    const told = await get(s, '/');
    same([told.status, told.ms < 1000, /^[1-9]\d*$/.test(told.headers['retry-after'] || ''), told.headers['cache-control'], /starting again/.test(told.text)], [503, true, true, 'no-store', true], `${mode}: visitors read at once that they should come back`);
    // who is still sending when the wait ends keeps the answer
    const sending = await slow_ones(PORT, () => ends(s) >= had + 3);
    same(Object.keys(sending), ['503'], `${mode}: also who is still sending when the next worker starts`);
    // an answer to HEAD has no body, a big body doesn't take the answer away, and who says nothing holds nobody up
    const mute = Array.from({ length: 100 }, () => { const c = net.connect(PORT, '127.0.0.1'); c.on('error', () => {}); return c; });
    const seen = { 503: 0 };
    for (let i = 0; i < 40; i++) { const r = await get(s, '/', i % 2 ? { method: 'HEAD' } : { method: 'POST', body: 'x'.repeat(300000), headers: { 'Content-Type': 'application/json' } }); seen[r.ms > 4000 ? 'late' : r.status] = (seen[r.ms > 4000 ? 'late' : r.status] || 0) + 1; await sleep(20); }
    mute.forEach(c => c.destroy());
    same(seen, { 503: 40 }, `${mode}: every kind of request gets it`);
    await sleep(2500);
    const starts = ends(s) - had - 1;
    check(starts >= 2 && starts <= 4, `${mode}: it waits longer from start to start`, `${starts}\n${s.log.slice(-900)}`);
    if (production) await sql('DELETE FROM trouble');
    else {
      // the developer mends it: that is tried at once, however long the wait is by now
      await until('', () => /another one in (4|8) s/.test(s.log.slice(s.log.lastIndexOf('the worker ended'))), 30000);
      const file = path.join(dir, 'ui/api.lyncb'), t = Date.now();
      fs.writeFileSync(file, fs.readFileSync(file, 'utf8').replace('IF WS-N > 0', 'IF WS-N > 1000'));
      check(await until('', async () => (await get(s, '/')).status === 200, 30000), `${mode}: a changed file ends the wait`, s.log.slice(-900));
      check(/Changed: starting again\n$/.test(s.log), `${mode}: and the terminal says so`, `${Date.now() - t} ms ${s.log.slice(-300)}`);
    }
    check(await until('', async () => (await get(s, '/')).status === 200, 20000), `${mode}: afterwards the site answers again`, s.log.slice(-900));
    const last = await get(s, '/crash'), next = await get(s, '/');
    same([last.status, next.status, next.ms < 3000], [500, 200, true], `${mode}: and the waiting is forgotten`);
  } finally { const t = Date.now(); await s.stop(); check(s.ended === 0 && Date.now() - t < 5000, `${mode}: it ends when asked`); }
}

// asked to end while it waits
await sql('DELETE FROM trouble; DELETE FROM lyn_jobs');
fs.writeFileSync(path.join(dir, 'ui/api.lyncb'), files['ui/api.lyncb']);
const s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
await sql('INSERT INTO trouble VALUES (1)');
await get(s, '/crash');
await until('', () => ends(s) >= 3);
const t = Date.now();
await s.stop();
check(s.ended === 0 && Date.now() - t < 1000, 'it ends at once while it waits', Date.now() - t);
done('Crashes');
