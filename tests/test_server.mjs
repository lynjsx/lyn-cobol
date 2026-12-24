// The server under load, with broken and slow requests, when a program of the app goes wrong, while the source
// changes, and jobs in more than one process.   node tests/test_server.mjs
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import path from 'node:path';
import { app, ask, check, done, program, rpc, run, same, serve, sleep, ports } from './lib.mjs';

const PORT = await ports();
const none = '       01 WS-N               PIC 9(6)    VALUE 0.';

/** Sends bytes as they are and gives everything that comes back */
const raw = (s, bytes, { half = false, wait = 15000 } = {}) => new Promise(r => {
  const c = net.connect(s.port, '127.0.0.1');
  let out = '';
  c.setTimeout(wait, () => c.destroy());
  c.on('connect', () => { c.write(bytes); if (half) c.end(); });
  c.on('data', d => out += d.toString('latin1'));
  c.on('error', () => {});
  c.on('close', () => r(out));
});
const status = text => Number(text.match(/^HTTP\/1\.1 (\d+)/)?.[1] || 0);
const post = (extra, body) => `POST /_lyn/rpc HTTP/1.1\r\nHost: localhost\r\nX-Lyn-Rpc: 1\r\nContent-Type: application/json\r\n${extra}\r\n${body}`;
const restarts = s => (s.log.match(/the worker ended/g) || []).length;

const files = {
  'src/pages/Index.lyncb': program('Index', `${none}\n       01 WS-LIST            PIC X(400)  VALUE "[1,2,3]" IS JSON.\n       01 WS-T               PIC X(20)   VALUE "a" IS STATE.`, `           CALL "LYN-DB-SCALAR-INT" USING "SELECT COUNT(*) FROM items" "[]" WS-N
           RETURN ( <main><p>{WS-N} items</p>{WS-LIST.map((x) => (<Part n={x} />))}<button onClick={CALL "size" USING WS-T GIVING WS-T}>{WS-T}</button></main> ).`).replace('WS-N               PIC 9(6) ', 'WS-N               BINARY-DOUBLE'),
  'src/Part.lyncb': program('Part', '       01 WS-X               PIC 9(6)    VALUE 0.', '           CALL "LYN-PROP-INT" USING "n" WS-X\n           RETURN ( <i>{WS-X}</i> ).').replace('PIC 9(6)    VALUE 0', 'BINARY-LONG VALUE 0'),
  'src/api.lyncb': [
    program('START-UP', none, `           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS items (id INTEGER PRIMARY KEY, name TEXT);"
           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS runs (id INTEGER PRIMARY KEY, n TEXT);"
           CALL "LYN-LIVE-ALLOW" USING "news" "public"
           GOBACK.`, '*> @Init\n'),
    program('size', `       01 WS-TEXT            PIC X(200000) VALUE SPACES.\n       01 WS-L               BINARY-LONG VALUE 0.\n       01 WS-E               PIC Z(8)9   VALUE ZERO.\n       01 WS-R               PIC X(9)    VALUE SPACES.`, `           CALL "LYN-RPC-ARG-STR" USING 1 WS-TEXT
           COMPUTE WS-L = FUNCTION LENGTH(FUNCTION TRIM(WS-TEXT))
           MOVE WS-L TO WS-E
           MOVE FUNCTION TRIM(WS-E) TO WS-R
           CALL "LYN-RPC-RETURN-TEXT" USING WS-R
           GOBACK.`, '*> @Public\n*> @Params(text: string)\n'),
    program('crash', '       01 WS-TABLE.\n          05 WS-CELL         PIC X OCCURS 5.\n       01 WS-I               BINARY-LONG VALUE 99999.', '           MOVE "x" TO WS-CELL(WS-I)\n           GOBACK.', '*> @Endpoint(GET, "/crash")\n'),
    program('open-transaction', none, '           CALL "LYN-DB-EXEC" USING "BEGIN IMMEDIATE" "[]"\n           CALL "LYN-DB-EXEC" USING "INSERT INTO items (name) VALUES (\'half\')" "[]"\n           CALL "LYN-RES-JSON" USING "{}"\n           GOBACK.', '*> @Endpoint(GET, "/half")\n'),
    program('echo', '       01 WS-A               PIC X(20)   VALUE SPACES.\n       01 WS-J               PIC X(80)   VALUE "{}".', `           CALL "LYN-BODY-GET" USING "amount" WS-A
           CALL "LYN-JSON-SET" USING WS-J "amount" WS-A
           CALL "LYN-RES-JSON" USING WS-J
           GOBACK.`, '*> @Endpoint(POST, "/echo")\n'),
    program('publish', none, '           CALL "LYN-LIVE-EMIT" USING "news" "{""n"":1}"\n           CALL "LYN-LIVE-EMIT" USING "other" "{""n"":2}"\n           CALL "LYN-RES-JSON" USING "{}"\n           GOBACK.', '*> @Endpoint(GET, "/publish")\n'),
    program('add-jobs', '       01 WS-I               BINARY-LONG VALUE 0.\n       01 WS-ID              BINARY-DOUBLE VALUE 0.', `           PERFORM VARYING WS-I FROM 1 BY 1 UNTIL WS-I > 60
               CALL "LYN-QUEUE-PUSH" USING "note" "[""hello""]" WS-ID
           END-PERFORM
           CALL "LYN-QUEUE-PUSH" USING "nobody" "{}" WS-ID
           CALL "LYN-RES-JSON" USING "{}"
           GOBACK.`, '*> @Endpoint(GET, "/jobs")\n'),
    program('hold', '       01 WS-ID              BINARY-DOUBLE VALUE 0.', `           CALL "LYN-QUEUE-PUSH" USING "note" "[""held""]" WS-ID
           CALL "LYN-DB-EXEC" USING "BEGIN" "[]"
           CONTINUE AFTER 1 SECONDS
           CALL "LYN-RES-JSON" USING "{}"
           GOBACK.`, '*> @Endpoint(GET, "/hold")\n'),
    program('note-job', '       01 WS-TEXT            PIC X(20)   VALUE SPACES.\n       01 WS-ID              BINARY-DOUBLE VALUE 0.\n       01 WS-ARGS            PIC X(80)   VALUE "[]".', `           CALL "LYN-RPC-ARG-STR" USING 1 WS-TEXT
           CALL "LYN-JOB-ID" USING WS-ID
           CALL "LYN-JSON-ADD-INT" USING WS-ARGS WS-ID
           CALL "LYN-DB-EXEC" USING "INSERT INTO runs (n) VALUES (?)" WS-ARGS
           CALL "LYN-RPC-RETURN-TEXT" USING WS-TEXT
           GOBACK.`, '*> @Job("note")\n'),
  ].join('\n'),
};
const dir = app('server', files);
const sql = async q => (await run(['-batch', path.join(dir, 'data/app.sqlite'), '.timeout 5000', q], { bin: 'sqlite3' })).out.trim();

let s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
try {
  // C1
  for (const kb of [1, 7, 8, 9, 64, 150]) same((await rpc(s, 'size', ['b'.repeat(kb * 1024)])).json, { ok: true, result: String(kb * 1024) }, `C1: a body of ${kb} KB arrives whole`);
  same((await rpc(s, 'size', ['b'.repeat(1100 * 1024)])).status, 413, 'C1: more than 1 MB is refused');
  // the same limit before Studio and the Admin Console read anything
  for (const url of ['/_lyn/studio/api/db/query', '/_lyn/studio/api/ui/install', '/_lyn/admin/api/invoke', '/_lyn/admin/api/login']) {
    const big = JSON.stringify({ sql: 'x'.repeat(1100 * 1024), bundle: 'x', id: 'x' });
    const r = await ask(s, url, { method: 'POST', headers: { 'Content-Type': 'application/json', 'X-Lyn-Studio': '1', 'X-Lyn-Admin': '1' }, body: big }).catch(e => ({ status: e.code }));
    same(r.status, 413, `C1: more than 1 MB to ${url} is refused`);
  }
  // S9: chunks, limits
  const body = JSON.stringify({ fn: 'size', args: ['b'.repeat(20000)] });
  const chunks = body.match(/.{1,777}/gs).map(c => `${c.length.toString(16)};x=y\r\n${c}\r\n`).join('') + '0\r\nTrailer: x\r\n\r\n';
  check((await raw(s, post('Transfer-Encoding: chunked\r\n', chunks))).includes('"result":"20000"'), 'S9: a chunked body arrives whole');
  const long = '/?q=' + 'a'.repeat(6000);
  same((await ask(s, long)).status, 200, 'S9: an address of 6000 characters is read, not cut');
  const get = (line, more = '') => `${line}\r\nHost: localhost\r\n${more}\r\n`;
  for (const [what, bytes, want] of [
    ['a longer address', get(`GET /?${'a'.repeat(9000)} HTTP/1.1`), 414],
    ['headers over 32 KB', get('GET / HTTP/1.1', `X-A: ${'a'.repeat(40000)}\r\n`), 431],
    ['101 headers', get('GET / HTTP/1.1', Array.from({ length: 101 }, (_, i) => `X-${i}: 1\r\n`).join('')), 400],
    ['a length and chunks', post('Content-Length: 5\r\nTransfer-Encoding: chunked\r\n', '0\r\n\r\n'), 400],
    ['two lengths', post('Content-Length: 2\r\nContent-Length: 3\r\n', '{}x'), 400],
    ['a negative length', post('Content-Length: -1\r\n', '{}'), 400],
    ['a length that is too large for a number', post(`Content-Length: ${'9'.repeat(40)}\r\n`, '{}'), 413],
    ['a chunk of 4 GB', post('Transfer-Encoding: chunked\r\n', 'ffffffff\r\n'), 413],
    ['a bad chunk', post('Transfer-Encoding: chunked\r\n', 'zz\r\n'), 400],
    ['another encoding', post('Transfer-Encoding: gzip, chunked\r\n', ''), 501],
    ['a folded header', get('GET / HTTP/1.1', 'X-A: 1\r\n folded\r\n'), 400],
    ['a space before the colon', get('GET / HTTP/1.1', 'X-A : 1\r\n'), 400],
    ['no Host', 'GET / HTTP/1.1\r\n\r\n', 400], ['two Hosts', get('GET / HTTP/1.1', 'Host: b\r\n'), 400],
    ['HTTP/2.0', get('GET / HTTP/2.0'), 505], ['nonsense', 'hello\r\n\r\n', 400], ['a zero byte', get('GET /\0 HTTP/1.1'), 400], ['only line ends', '\n\n\n\n\r\n\r\n', 400],
  ]) same(status(await raw(s, bytes)), want, `S9: ${what}`);
  // refused before all of it was read: who goes on sending still gets the answer, and no cut connection
  for (const [what, type, mb, want] of [['JSON', 'application/json', 3, 413], ['a form', 'application/x-www-form-urlencoded', 24, 413], ['an upload', 'multipart/form-data; boundary=q', 60, 413]]) {
    const head = `POST /nowhere HTTP/1.1\r\nHost: localhost\r\nContent-Type: ${type}\r\nContent-Length: ${mb * 1048576}\r\n\r\n`, t = Date.now();
    const told = await raw(s, Buffer.concat([Buffer.from(head), Buffer.alloc(mb * 1048576, 'a=1&')]));
    check(status(told) === want && told.endsWith('413 Payload Too Large\n') && Date.now() - t < 5000, `${what} of ${mb} MB to an address that isn't there: the answer arrives whole`, `${Date.now() - t} ms ${told.slice(0, 200)}`);
  }
  // the same over a slow line, by somebody who reads the answer only when all is sent, as browsers do
  {
    const c = net.connect(s.port, '127.0.0.1');
    let told = '', broke = '';
    c.on('error', e => broke = e.code);
    const over = new Promise(r => c.on('close', r));
    c.write(`POST /nowhere HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: 3000000\r\n\r\n`);
    for (let i = 0; i < 30 && !broke; i++) { c.write(Buffer.alloc(100000, 'a')); await sleep(100); }
    c.on('data', d => told += d);
    await over;
    same([broke, status(told)], ['', 413], 'a refused body that takes three seconds to send: the answer arrives');
  }
  same(status(await raw(s, get('GET / HTTP/1.1', `X-A: ${'a'.repeat(2000000)}\r\n`))), 431, 'headers of 2 MB: the answer arrives too');
  // a form of the greatest size, each name a new one
  let names = '';
  for (let i = 0; names.length < 1040000; i++) names += `${i.toString(36)}=&`;
  const t2 = Date.now(), wide = await ask(s, '/nowhere', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: names });
  check(wide.status < 500 && Date.now() - t2 < 3000, 'a form with 200,000 names holds nobody up', `${wide.status} after ${Date.now() - t2} ms`);
  // a body that ends before its length: the program never sees half of it
  const echo = (more, text) => `POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/x-www-form-urlencoded\r\n${more}\r\n${text}`;
  same(/"amount":"100"/.test(await raw(s, echo('Content-Length: 10\r\n', 'amount=100'))), true, 'a whole form');
  for (const [what, bytes] of [['a form', echo('Content-Length: 10\r\n', 'amount=1')], ['chunks', echo('Transfer-Encoding: chunked\r\n', '8\r\namount=1\r\n')], ['a chunk', echo('Transfer-Encoding: chunked\r\n', 'a\r\namount=1')]]) {
    const r = await raw(s, bytes, { half: true });
    same([[0, 400].includes(status(r)), r.includes('amount')], [true, false], `${what} that is cut off is refused`);
  }
  // JSON that is none: an endpoint isn't run with an empty body
  const json = text => ask(s, '/echo', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: text });
  for (const text of ['{"amount":"100"', '{"amount":"\\ud800"}', 'amount=100', '{"amount":1} x']) { const r = await json(text); same([r.status, r.json?.error], [400, "The body isn't JSON"], `${text} to an endpoint`); }
  same([(await json('{"amount":"100"}')).text, (await json(' \n')).status, (await json('[1]')).status], ['{"amount":"100"}', 200, 200], 'JSON, nothing, and a list, which has no fields');
  const t0 = Date.now(); // goes on beside the checks below
  const half = raw(s, 'GET / HTTP/1.1\r\nHost: lo').then(r => [status(r), Date.now() - t0]);

  // C2
  const codes = {};
  await Promise.all(Array.from({ length: 50 }, async (_, v) => {
    for (let i = 0; i < 20; i++) { const r = await (v % 5 ? ask(s, '/') : rpc(s, 'size', ['x'.repeat(v * 100 + i + 1)])).catch(e => ({ status: e.code || e.message, text: '' }));
      const good = v % 5 ? r.text.replace(/<!--.*?-->/g, '').includes('<p>0 items</p><i>1</i><i>2</i><i>3</i>') && r.text.endsWith('</html>\n') : r.json?.result === String(v * 100 + i + 1);
      const k = r.status === 200 && good ? 'good' : String(r.status); codes[k] = (codes[k] || 0) + 1; }
  }));
  same(codes, { good: 1000 }, 'C2: fifty visitors at once, every answer whole');
  // slow visitors don't keep others waiting
  const slow = Array.from({ length: 60 }, () => { const c = net.connect(PORT, '127.0.0.1'); c.on('error', () => {}); c.write('POST /_lyn/rpc HTTP/1.1\r\nHost: x\r\nContent-Length: 100\r\n\r\n{'); return c; });
  const t1 = Date.now();
  same((await ask(s, '/')).status, 200, 'S9: with sixty slow visitors a page is served');
  check(Date.now() - t1 < 2000, 'S9: at once');
  slow.forEach(c => c.destroy());
  // more connections than there are places
  let told = '';
  const many = Array.from({ length: 300 }, () => { const c = net.connect(PORT, '127.0.0.1'); c.on('error', () => {}); c.on('data', d => told += d); c.write('GET / HT'); return c; });
  for (let i = 0; i < 100 && !told; i++) await sleep(25);
  check(/^HTTP\/1\.1 503 [^]*Retry-After: 2/.test(told), 'S9: too many connections are told to come back', told.slice(0, 200));
  many.forEach(c => c.destroy());
  for (let i = 0; i < 100 && (await ask(s, '/').catch(() => ({}))).status !== 200; i++) await sleep(50);
  same((await ask(s, '/')).status, 200, 'S9: and afterwards all is well');

  // C3: broken requests of every kind
  let seed = 7;
  const random = n => { seed = (seed * 1103515245 + 12345) % 2147483648; return Math.floor(seed / 2147483648 * n); };
  const bases = [get('GET / HTTP/1.1'), get('GET /?q=%zz%0&n=1 HTTP/1.1', 'Cookie: a=b; =; lyn_session=x.y\r\n'), post('Content-Length: 25\r\n', '{"fn":"size","args":["a"]}'),
    post('Content-Type: multipart/form-data; boundary=q\r\nContent-Length: 60\r\n', '--q\r\nContent-Disposition: form-data; name="a"; filename="b"\r\n\r\nx\r\n--q--'), get('GET /_lyn/live?channels=a,b,,&since=-1 HTTP/1.1'), get('GET /_lyn/admin/api/schema HTTP/1.1', 'X-Lyn-Admin: 1\r\n')];
  const broken = Array.from({ length: 400 }, () => {
    let b = Buffer.from(bases[random(bases.length)], 'latin1');
    for (let k = random(5) + 1; k--;) { const at = random(b.length); const x = random(3); b = x === 0 ? Buffer.concat([b.subarray(0, at), Buffer.from([random(256)]), b.subarray(at + 1)]) : x === 1 ? Buffer.concat([b.subarray(0, at), b.subarray(at + random(30))]) : Buffer.concat([b.subarray(0, at), Buffer.from(Array.from({ length: [1, 5, 300, 5000][random(4)] }, () => random(256))), b.subarray(at)]); if (!b.length) b = Buffer.from('x'); }
    return b;
  });
  for (let i = 0; i < broken.length; i += 20) await Promise.all(broken.slice(i, i + 20).map(b => raw(s, b, { half: true, wait: 4000 })));
  same((await ask(s, '/')).status, 200, 'C3: after 400 broken requests the server answers');
  same(restarts(s), 0, 'C1-C3: and it is still the same worker');

  const [halfStatus, halfTime] = await half;
  check([0, 408].includes(halfStatus) && halfTime > 5000 && halfTime < 14000, 'S9: half a request is over after 10 seconds', [halfStatus, halfTime]);

  // a transaction that a program leaves open
  await ask(s, '/half');
  same([await sql('SELECT COUNT(*) FROM items'), (await ask(s, '/')).status], ['0', 200], 'a transaction left open is rolled back');

  // events as they come
  const events = await new Promise((ok, fail) => {
    let text = '';
    const r = http.get(`${s.base}/_lyn/live?channels=news&stream=1`, res => { same(res.headers['content-type'], 'text/event-stream; charset=utf-8', 'B5: live is a stream'); res.on('data', d => { text += d; if (text.includes('data:')) { setTimeout(() => { r.destroy(); ok(text); }, 400); } }); ask(s, '/publish'); });
    r.on('error', () => {}); setTimeout(() => fail(new Error('no event')), 8000).unref();
  });
  check(/data: .*"n":1/.test(events) && !events.includes('"n":2'), 'B5: an event arrives, and only of that channel', events);

  // a program that goes wrong ends one request, not the site
  const before = restarts(s);
  const hurt = await ask(s, '/crash').catch(e => ({ status: e.code }));
  check(hurt.status !== 200, 'a subscript outside its table is an error', hurt.status);
  let back = 0;
  for (let i = 0; i < 200 && !back; i++) { back = (await ask(s, '/').catch(() => ({}))).status === 200; if (!back) await sleep(50); }
  check(back, 'after that the site answers again', s.log);
  check(restarts(s) - before <= 1, 'with at most one new worker', s.log);
} finally { await s.stop(); }
same(s.ended, 0, 'the server ends when asked');

// ---- jobs in three processes ----
await sql('DELETE FROM runs');
s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
try {
  same((await ask(s, '/jobs')).status, 200, 'jobs are queued');
  const workers = await Promise.all([1, 2, 3].map(() => run(['queue:work', dir, '--once'])));
  check(workers.every(w => w.code === 0), 'three queue:work processes', workers.map(w => w.out));
  same(await sql("SELECT COUNT(*), COUNT(DISTINCT n) FROM runs"), '60|60', 'every job ran once');
  same(await sql("SELECT status, COUNT(*), MAX(attempts) FROM lyn_jobs WHERE type='note' GROUP BY status"), 'completed|60|1', 'and is done');
  check(/No program has/.test(await sql("SELECT last_error FROM lyn_jobs WHERE type='nobody'")), 'a job nobody does says so');
} finally { await s.stop(); }
await sql("DELETE FROM runs; DELETE FROM lyn_jobs;");
s = await serve(dir, PORT);
try {
  await ask(s, '/jobs');
  for (let i = 0; i < 200 && await sql("SELECT COUNT(*) FROM lyn_jobs WHERE status='completed'") !== '60'; i++) await sleep(100);
  same(await sql("SELECT COUNT(*), COUNT(DISTINCT n) FROM runs"), '60|60', 'the server does jobs itself too');
  // A request with an open transaction, which is undone at its end, while a job waits: taking the job isn't undone with it
  await sql('DELETE FROM runs');
  for (let i = 0; i < 3; i++) await ask(s, '/hold');
  for (let i = 0; i < 100 && await sql("SELECT COUNT(*) FROM lyn_jobs WHERE type='note' AND status<>'completed'") !== '0'; i++) await sleep(100);
  await sleep(600);
  same([await sql('SELECT COUNT(*), COUNT(DISTINCT n) FROM runs'), s.log.includes('took longer than its lease')], ['3|3', false], 'a job is done once, also when it was taken during a transaction that is undone');

  // ---- changes while developing (B5) ----
  const stream = [];
  const hmr = http.get(`${s.base}/_lyn/hmr`, res => res.on('data', d => stream.push(String(d))));
  hmr.on('error', () => {});
  for (let i = 0; i < 100 && !stream.length; i++) await sleep(50);
  check(stream.join('').includes('"code"'), 'B5: the reload stream stays open and says which code runs', stream);
  const file = path.join(dir, 'src/Part.lyncb'), old = fs.readFileSync(file, 'utf8');
  const until = async (want, what) => { for (let i = 0; i < 400; i++) { const r = await ask(s, '/').catch(() => null); if (r && want(r)) return check(true, what); await sleep(50); } check(false, what, s.log.slice(-600)); };
  fs.writeFileSync(file, old.replace('<i>{WS-X}</i>', '<b>new {WS-X}</b>'));
  await until(r => r.text.includes('<b>new 1</b>'), 'B5: changed source is on the page without a restart by hand');
  fs.writeFileSync(file, old.replace('{WS-X}', '{WS-Y}'));
  await until(r => r.status === 500 && r.text.includes('WS-Y'), 'a mistake is shown in the browser');
  // which file, which line and why: for the developer at this computer, not for who comes through a tunnel
  const asked = [{}, { 'X-Forwarded-For': '192.0.2.7' }, { Host: 'abc.example-tunnel.dev' }].map(async headers => {
    const page = await ask(s, '/', { headers: { Accept: 'text/html', ...headers } });
    const fn = await ask(s, '/_lyn/rpc', { method: 'POST', headers: { 'Content-Type': 'application/json', 'X-Lyn-Rpc': '1', ...headers }, body: '{"fn":"x","args":[]}' });
    return [page.status, /src\/Part\.lyncb:\d+: .*WS-Y/.test(page.text), /Part|WS-|lyncb/.test(page.text), /terminal/.test(page.text), fn.status, fn.json?.ok, /src\/Part\.lyncb:\d+: .*WS-Y/.test(fn.json?.error), fn.json?.error === 'Server error'];
  });
  same(await Promise.all(asked), [[500, true, true, false, 500, false, true, false], [500, false, false, true, 500, false, false, true], [500, false, false, true, 500, false, false, true]], 'where and what it is, only the developer at this computer reads');
  check(/src\/Part\.lyncb:\d+: .*WS-Y/.test(s.log), 'the terminal has it', s.log.slice(-400));
  fs.writeFileSync(file, old);
  await until(r => r.status === 200 && r.text.includes('<i>1</i>'), 'and goes away when it is right again');
  hmr.destroy();
} finally { await s.stop(); }

// ---- a program that goes wrong: which file, and which line of it ----
const table = `${none}\n       01 WS-T.\n          05 WS-E            PIC 9(3)    OCCURS 3 TIMES.\n       01 WS-I               PIC 9(3)    VALUE 1.\n       01 WS-S               PIC 9(3)    VALUE 0 IS STATE.`;
const WRONG = '           MOVE WS-E(WS-I) TO WS-N'; // is searched for in the files: the line that has to be named
const long = '           RETURN ( <main>\n             <ul>\n               {[1, 2].map((n) => (\n                 <li>{n}</li>\n               ))}\n             </ul>\n             <button onClick={ADD 1 TO WS-S}>{WS-S}</button>\n           </main> ).';
const wrong = app('goes-wrong', {
  'ui/pages/Index.lyncb': program('Index', none, '           RETURN ( <p>all is well</p> ).'),
  // after a component of the same file and markup of several lines, both with browser code
  'ui/pages/two.lyncb': `${program('First', table, long)}\n${program('Two', table, `           MOVE 2 TO WS-I\n           IF WS-S = 5\n${long.slice(0, -1)}\n           END-IF\n           MOVE 7 TO WS-I\n\n${WRONG}\n           RETURN ( <p>{WS-N}</p> ).`)}`,
  // in a component, below markup of several lines on the page that uses it
  'ui/pages/shop.lyncb': program('Shop', table, long.replace('<ul>', '<Price at={8} />\n             <ul>')),
  'ui/Price.lyncb': program('Price', `${table}\n       01 WS-AT              BINARY-LONG VALUE 0.`, `           CALL "LYN-PROP-INT" USING "at" WS-AT\n           MOVE WS-AT TO WS-I\n${WRONG}\n           RETURN ( <b>{WS-N}</b> ).`),
  // a subscript beside a field that the page keeps: this didn't compile
  'ui/pages/sum.lyncb': program('Sum', table.replace('PIC 9(3)    OCCURS 3 TIMES', 'PIC 9(3)    VALUE 4 OCCURS 3 TIMES'), '           MOVE 2 TO WS-I\n           ADD WS-E(WS-I) TO WS-S\n           RETURN ( <p>{WS-S}<button onClick={ADD 1 TO WS-S}>+</button><button onClick={CALL "cut" GIVING WS-S}>?</button></p> ).'),
  'ui/pages/says.lyncb': program('Says', none, '           CALL "LYN-DB-EXEC" USING "DELETE FROM nowhere"\n               "[]"\n           RETURN ( <main>\n             <p>went on</p>\n             <Throws />\n           </main> ).'),
  'ui/Throws.lyncb': program('Throws', none, '\n           CALL "LYN-RPC-THROW" USING "not today"\n           RETURN ( <b>x</b> ).'),
  'ui/pages/part.cpy': '      *> a copybook\n           MOVE 9 TO WS-I\n           MOVE WS-E(WS-I) TO WS-N.\n'.replace('      *>', '*>'),
  'ui/pages/copied.lyncb': program('Copied', table, `           COPY "part.cpy".\n           RETURN ( <p>{WS-N}</p> ).`),
  'ui/api.lyncb': [
    program('cut', table, `           MOVE 4 TO WS-I\n${WRONG}\n           GOBACK.`, '*> @Public\n'),
    program('push', '       01 WS-ID              BINARY-DOUBLE VALUE 0.', '           CALL "LYN-QUEUE-PUSH" USING "broken" "[]" WS-ID\n           CALL "LYN-RES-JSON" USING "{}"\n           GOBACK.', '*> @Endpoint(GET, "/push")\n'),
    program('broken-job', table, `           CALL "LYN-DB-EXEC" USING "BEGIN IMMEDIATE" "[]"\n           MOVE 5 TO WS-I\n${WRONG.replace('WS-N', 'WS-S')}\n           GOBACK.`, '*> @Job("broken")\n'),
  ].join('\n'),
});
const lineOf = (file, text) => fs.readFileSync(path.join(wrong, file), 'utf8').split('\n').findIndex(l => l.includes(text)) + 1;
const at = (file, text = WRONG.trim()) => `${path.join(wrong, file)}:${lineOf(file, text)}: `;
for (const production of [false, true]) {
  const w = await serve(wrong, PORT, { env: { LYN_JOBS: 'off', ...(production ? { LYN_ENV: 'production', APP_KEY: 'a'.repeat(64) } : {}) } });
  try {
    const alive = async () => { for (let i = 0; i < 400; i++) { if ((await ask(w, '/').catch(() => ({}))).status === 200) return true; await sleep(50); } return false; };
    const tunnel = { 'X-Forwarded-For': '192.0.2.7' };
    const cases = [['/two', at('ui/pages/two.lyncb'), "subscript of 'WS-E' out of bounds: 7"], ['/shop', at('ui/Price.lyncb'), "subscript of 'WS-E' out of bounds: 8"], ['/copied', at('ui/pages/part.cpy', 'MOVE WS-E'), "subscript of 'WS-E' out of bounds: 9"]];
    for (const [url, place, why] of production ? cases.slice(0, 1) : cases) for (const headers of [{}, tunnel]) {
      const before = w.log.length, r = await ask(w, url, { headers }).catch(e => ({ status: e.code, text: '' }));
      const shown = r.text.replaceAll('&#39;', "'"), here = !production && !headers['X-Forwarded-For'];
      same([r.status, r.headers?.['cache-control'], r.headers?.['x-content-type-options']], [500, 'no-store', 'nosniff'], `${url}: an answer with 500`);
      same([shown.includes(`${place}${why}</pre>`), /lyncb|WS-|bounds|\.cpy|Lyn error/.test(shown)], [here, here], `${url}: file, line and reason, for the developer at this computer only`);
      check(await alive(), 'the site answers again', w.log.slice(-400));
      const said = w.log.slice(before);
      check(said.includes(`[lyn] ${place}${why}\n`) && !/error: subscript/.test(said), `${url}: the terminal names the app's file and line, once`, said);
    }
    // a function gets JSON
    for (const headers of production ? [{}] : [{}, tunnel]) {
      const r = await rpc(w, 'cut', [], '', headers).catch(e => ({ status: e.code }));
      same([r.status, r.json], [500, { ok: false, error: production || headers['X-Forwarded-For'] ? 'Server error' : `${at('ui/api.lyncb')}subscript of 'WS-E' out of bounds: 4` }], 'a function that goes wrong answers JSON');
      await alive();
    }
    const head = await raw(w, 'HEAD /two HTTP/1.1\r\nHost: localhost\r\n\r\n');
    check(status(head) === 500 && head.endsWith('\r\n\r\n'), 'HEAD: the head only', head);
    await alive();
    if (production) continue;
    const sum = await ask(w, '/sum');
    check(sum.status === 200 && />4</.test(sum.text.replace(/<!--.*?-->/g, '')) && !/WS-E/.test(sum.text), 'a subscript in the start value of a kept field', sum.text.slice(0, 400));
    const before = w.log.length;
    check((await ask(w, '/says')).text.includes('went on'), 'a failed statement and a part that throws don\'t end the page');
    const said = w.log.slice(before);
    check(said.includes(`[lyn] ${at('ui/pages/says.lyncb', 'DELETE FROM nowhere')}SQL: no such table: nowhere in: DELETE`), 'a failed SQL statement: the line of its CALL', said);
    check(said.includes(`[lyn] ${at('ui/Throws.lyncb', 'LYN-RPC-THROW')}Throws: not today\n`), 'a part that throws: where', said);
    // a job that ends its process has failed, and says why
    await ask(w, '/push');
    const work = await run(['queue:work', wrong, '--once']);
    const why = `${at('ui/api.lyncb', 'MOVE WS-E(WS-I) TO WS-S')}subscript of 'WS-E' out of bounds: 5`;
    check(work.code !== 0 && work.out.includes(`[lyn] ${why}\n`), 'queue:work ends with it', work.out);
    const job = (await run(['-batch', path.join(wrong, 'data/app.sqlite'), "SELECT status || '|' || attempts || '|' || lease || '|' || last_error FROM lyn_jobs"], { bin: 'sqlite3' })).out.trim();
    same(job, `pending|1||${why}`, 'the job waits for its next try, with the reason, although it left a transaction open');
  } finally { await w.stop(); }
}

// ---- the server's own start ----
const taken = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
const second = await run(['serve', dir, '--port', String(PORT)]);
check(second.code !== 0 && /cannot listen/.test(second.out), 'a port that is taken is an error', second.out);
await taken.stop();
done('Server');
