// Studio's Activity pages: Live Hub, Schedules and Sent Mail, and what is kept for them in .lyn-cache/studio.   node tests/test_activity.mjs
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import { hostname } from 'node:os';
import path from 'node:path';
import { LYNCB, app, ask, check, done, program, run, same, serve, sleep, ports } from './lib.mjs';

const PORT = await ports();
const S = '/_lyn/studio/api/', X = { 'X-Lyn-Studio': '1', 'Content-Type': 'application/json' };
const ADDRESS = 'redis://ada:S3cr/et@1@10.0.0.9:6379', HIDDEN = '••••••••', TOKEN = 'tok-12345678/x';
const NOBODY = "The database can't be read, so Lyn can't tell who may come in here. The server's terminal or log has the details.";
let s;
const get = (action, headers = X) => ask(s, S + action, { headers });
const post = (action, body = {}, headers = {}) => ask(s, S + action, { method: 'POST', headers: { ...X, ...headers }, body: typeof body === 'string' ? body : JSON.stringify(body) });
const call = (url, body = {}) => ask(s, url, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
const until = async (what, f) => { for (let i = 0; i < 900; i++) { try { const v = await f(); if (v) return v; } catch { /* starting again */ } await sleep(100); } check(false, `in time: ${what}`); return null; };
const sql = async (dir, q) => (await run(['-batch', path.join(dir, 'database/app.sqlite'), '.timeout 5000', q], { bin: 'sqlite3' })).out.trim();
const studio = (dir, ...more) => path.join(dir, '.lyn-cache/studio', ...more);
const mode = f => (fs.statSync(f).mode & 0o777).toString(8);
const all = d => fs.existsSync(d) ? fs.readdirSync(d, { recursive: true }).map(f => path.join(d, f)) : [];
const DATABASE = { database: 'database/app.sqlite' };

const rcpt = []; // who the relay was told to send to
const relay = net.createServer(c => {
  let data = false;
  c.on('error', () => {});
  c.write('220 ready\r\n');
  c.on('data', d => {
    if (data) { if (d.toString().endsWith('\r\n.\r\n')) { data = false; c.write('250 taken\r\n'); } return; }
    for (const line of d.toString().split('\r\n').filter(Boolean)) {
      if (/^RCPT/.test(line)) rcpt.push(line);
      if (/^RCPT TO:<refused/.test(line)) c.write('550 S3cr/et@1 no such user\r\n');
      else if (line === 'QUIT') c.end('421 S3cr/et@1 going away\r\n'); // the mail was taken by then
      else if (line === 'DATA') { data = true; c.write('354 go on\r\n'); } else c.write('250 ok\r\n');
    }
  });
});
await new Promise(r => relay.listen(PORT + 3, '127.0.0.1', r));

const none = '       01 WS-N               PIC 9(6)    VALUE 0.';
const note = what => `           CALL "LYN-DB-EXEC" USING "INSERT INTO effects (what) VALUES ('${what}')" "[]"`;
const task = (name, when, body, fields = none) => program(name, fields, `${body}\n           GOBACK.`, `*> @Scheduled("${when}")\n`);
const endpoint = (name, how, fields, body) => program(name, fields, `${body}\n           GOBACK.`, `*> @Endpoint(${how})\n`);
const SECRETS = `           STRING "${ADDRESS} said no: " "password=hunter2 ${TOKEN}" DELIMITED BY SIZE INTO WS-WHY`;
const WHY = '       01 WS-WHY             PIC X(200)  VALUE SPACES.';
const CRASH = ['           MOVE "x" TO WS-CELL(WS-I)', '       01 WS-TABLE.\n          05 WS-CELL         PIC X OCCURS 5.\n       01 WS-I               BINARY-LONG VALUE 99999999.'];
/** A task that opens a file that isn't there, without a FILE STATUS: libcob ends the process */
const NO_FILE = `*> @Scheduled("0 0 1 1 *")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. NO-FILE.
       ENVIRONMENT DIVISION.
       INPUT-OUTPUT SECTION.
       FILE-CONTROL.
           SELECT IN-FILE ASSIGN TO "storage/nothing.txt".
       DATA DIVISION.
       FILE SECTION.
       FD IN-FILE.
       01 IN-LINE            PIC X(80).
       PROCEDURE DIVISION.
           OPEN INPUT IN-FILE
           GOBACK.
       END PROGRAM NO-FILE.
`;
const TASKS = [
  task('NIGHTLY', '0 3 * * *', note('nightly')),
  task('NEVER', '0 0 31 2 *', `           DISPLAY "printed by a task"\n           DISPLAY "and on stderr" UPON SYSERR\n${note('never')}\n           MOVE 8 TO RETURN-CODE`),
  task('FAILS', '0 0 29 2 *', `${note('undone')}\n${SECRETS}\n           CALL "LYN-RPC-THROW" USING WS-WHY`, WHY),
  task('CRASHES', '0 0 1 1 *', ...CRASH),
  NO_FILE,
  task('KILLED', '0 0 1 1 *', '           CALL "SYSTEM" USING "kill -9 $PPID"'),
  task('SLOW', '0 0 1 1 *', `${note('slow')}\n           CONTINUE AFTER 1.2 SECONDS`),
  task('LONGER', '0 0 1 1 *', `           CONTINUE AFTER 7 SECONDS\n${note('longer')}`),
  task('OPEN-ONE', '0 0 1 1 *', `           CALL "LYN-DB-EXEC" USING "BEGIN" "[]"\n${note('left open')}`),
  task('GOES-ON', '0 0 1 1 *', '           CALL "SYSTEM" USING "sleep 12 &"'),
  task('NO-WORDS', '0 0 1 1 *', '           CALL "LYN-RPC-THROW" USING " "'),
  task('WRITES', '0 0 1 1 *', '           CALL "LYN-MAIL-SEND" USING "ann@example.com" "From a task" "x" WS-OK', '       01 WS-OK              BINARY-LONG VALUE 0.'),
  task('MINUTE', '* * * * *', note('minute')),
  program('LETTER', '       01 WS-SUBJECT         PIC X(60)   VALUE SPACES.\n       01 WS-OK              BINARY-LONG VALUE 0.', '           CALL "LYN-RPC-ARG-STR" USING 1 WS-SUBJECT\n           CALL "LYN-MAIL-SEND" USING "ben@example.com" WS-SUBJECT "by a worker" WS-OK\n           MOVE 8 TO RETURN-CODE\n           GOBACK.', '*> @Job("letter")\n'),
  program('BYTES-JOB', WHY, `           STRING "${ADDRESS} " "password='a b' ${TOKEN}" DELIMITED BY SIZE INTO WS-WHY\n           CALL "LYN-RPC-THROW" USING WS-WHY\n           GOBACK.`, '*> @Job("bytes")\n'),
  program('HALF', '       01 WS-P               BINARY-LONG VALUE 50.', `           CALL "LYN-JOB-PROGRESS" USING WS-P "at ${ADDRESS}"\n           GOBACK.`, '*> @Job("half")\n'),
].join('\n');
const FILES = {
  '.env': `APP_KEY=0123456789abcdef0123456789abcdef\nMAIL_DRIVER=smtp\nMAIL_FROM=Shop <shop@example.com>\nSMTP_HOST=127.0.0.1\nSMTP_PORT=${PORT + 3}\nAPI_TOKEN=${TOKEN}\nSHORT_TOKEN=no\n`,
  'ui/pages/Index.lyncb': program('Index', none, '           RETURN ( <main><h1>Home</h1></main> ).'),
  'ui/Tasks.lyncb': TASKS,
  'ui/Api.lyncb': [
    program('RULES', none, `           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS effects (id INTEGER PRIMARY KEY, what TEXT);"
           CALL "LYN-LIVE-ALLOW" USING "orders" "public"
           CALL "LYN-LIVE-ALLOW" USING "orders:*" "public"
           CALL "LYN-LIVE-ALLOW" USING "private" "auth"
           GOBACK.`, '*> @Init\n'),
    endpoint('API-EMIT', 'POST, "/api/emit"', '       01 WS-CH              PIC X(40)   VALUE SPACES.\n       01 WS-P               PIC X(300)  VALUE SPACES.', '           CALL "LYN-BODY-GET" USING "channel" WS-CH\n           CALL "LYN-BODY-GET" USING "payload" WS-P\n           CALL "LYN-LIVE-EMIT" USING WS-CH WS-P'),
    endpoint('API-MAIL', 'POST, "/api/mail"', '       01 WS-TO              PIC X(100)  VALUE SPACES.\n       01 WS-SUBJECT         PIC X(3000) VALUE SPACES.\n       01 WS-TEXT            PIC X(400000) VALUE SPACES.\n       01 WS-OK              BINARY-LONG VALUE 0.\n       01 WS-SENT            BINARY-DOUBLE VALUE 0.\n       01 WS-OUT             PIC X(40)   VALUE "{}".', `           CALL "LYN-BODY-GET" USING "to" WS-TO
           CALL "LYN-BODY-GET" USING "subject" WS-SUBJECT
           CALL "LYN-BODY-GET" USING "text" WS-TEXT
           CALL "LYN-MAIL-SEND" USING WS-TO WS-SUBJECT WS-TEXT WS-OK
           MOVE WS-OK TO WS-SENT
           CALL "LYN-JSON-SET-INT" USING WS-OUT "sent" WS-SENT
           CALL "LYN-RES-JSON" USING WS-OUT`),
    endpoint('API-ODD', 'POST, "/api/odd-mail"', '       01 WS-TEXT            PIC X(300000) VALUE ALL X"E9".\n       01 WS-SUBJECT         PIC X(5)    VALUE SPACES.\n       01 WS-OK              BINARY-LONG VALUE 0.', '           MOVE "Grüße" TO WS-SUBJECT\n           CALL "LYN-MAIL-SEND" USING "ann@example.com" WS-SUBJECT WS-TEXT WS-OK\n           CALL "LYN-RES-JSON" USING "{}"'),
    endpoint('API-FAILS', 'POST, "/api/fails"', WHY, `${SECRETS}\n           CALL "LYN-RPC-THROW" USING WS-WHY`),
    endpoint('API-TELLS', 'GET, "/api/tells"', '       01 WS-OUT             PIC X(400)  VALUE "{}".', `           CALL "LYN-JSON-SET" USING WS-OUT "up" "${ADDRESS}"\n           CALL "LYN-JSON-SET" USING WS-OUT "q" "password='x"\n           CALL "LYN-JSON-SET" USING WS-OUT "to" "ann@x.example"\n           CALL "LYN-RES-JSON" USING WS-OUT`),
    endpoint('API-SAYS', 'GET, "/api/says"', none, `           CALL "LYN-RES-TEXT" USING 200 "at ${ADDRESS}"`),
    // an odd number of bytes before the letters of two: the cut is inside one
    endpoint('API-LONG', 'GET, "/api/long"', '       01 WS-SQL.\n          05 FILLER          PIC X(16)   VALUE "SELECT ? AS a, \'".\n          05 FILLER          PIC X       VALUE "x".\n          05 FILLER          PIC X(300000) VALUE ALL "é".\n          05 FILLER          PIC X(6)    VALUE "\' AS b".\n       01 WS-OUT             PIC X(100)  VALUE SPACES.', '           CALL "LYN-DB-ONE" USING WS-SQL "[""hunter2""]" WS-OUT\n           CALL "LYN-RES-JSON" USING "{}"'),
    endpoint('API-ODD-SQL', 'GET, "/api/odd-sql"', '       01 WS-SQL.\n          05 FILLER          PIC X(16)   VALUE "SELECT ? AS a, \'".\n          05 FILLER          PIC X(90000) VALUE ALL "INTO [ ".\n          05 FILLER          PIC X(6)    VALUE "\' AS b".\n       01 WS-OUT             PIC X(100)  VALUE SPACES.', '           CALL "LYN-DB-ONE" USING WS-SQL "[""hunter2""]" WS-OUT\n           CALL "LYN-DB-ONE" USING "SELECT ? AS a, \'INTO somewhere\' AS b" "[""plain""]" WS-OUT\n           CALL "LYN-RES-JSON" USING "{}"'),
    endpoint('AWAY', 'GET, "/away"', '       01 WS-TO              PIC X(100)  VALUE SPACES.', '           CALL "LYN-QUERY-GET" USING "to" WS-TO\n           CALL "LYN-PAGE-REDIRECT" USING WS-TO'),
    endpoint('API-PUSH', 'POST, "/api/push"', '       01 WS-JOB             PIC X(20)   VALUE SPACES.\n       01 WS-SUBJECT         PIC X(60)   VALUE SPACES.\n       01 WS-ARGS            PIC X(100)  VALUE "[]".\n       01 WS-ID              BINARY-DOUBLE VALUE 0.', `           CALL "LYN-BODY-GET" USING "job" WS-JOB
           CALL "LYN-BODY-GET" USING "subject" WS-SUBJECT
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-SUBJECT
           CALL "LYN-QUEUE-PUSH" USING WS-JOB WS-ARGS WS-ID`),
  ].join('\n'),
};
const asItIs = await run(['check', app('activity', FILES, DATABASE)]);
same(asItIs.code, 0, 'the app of this test is right', asItIs.out);
if (asItIs.code) console.log(asItIs.out);

// ---------------------------------------------------------------------------------------------------------------------
// Guards, and what isn't there
// ---------------------------------------------------------------------------------------------------------------------
let dir = app('activity', FILES, DATABASE);
s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
try {
  const features = (await get('overview')).json.features;
  for (const f of ['activity.live', 'activity.schedules', 'activity.mail', 'diagnostics.files']) check(features.includes(f), `${f} is listed`);
  for (const f of ['db.connections', 'activity.workflows', 'activity.traces']) check(!features.includes(f), `${f} isn't`);
  for (const a of ['db/connections', 'workflows', 'workflows/run?id=1', 'traces', 'traces/trace?id=1', 'traces/clear', 'live/', 'mail/other']) {
    const r = await get(a);
    same([r.status, r.json], [404, { error: 'Unknown studio endpoint' }], `${a} isn't there`);
  }
  for (const a of ['live', 'schedules', 'mail', 'mail/message?id=1']) {
    same((await get(a, { ...X, 'Sec-Fetch-Site': 'cross-site' })).status, 403, `${a} from another site`);
    same((await get(a, { ...X, Host: 'evil.example' })).status, 403, `${a} at another name`);
    same((await get(a, { ...X, 'X-Forwarded-For': '203.0.113.9' })).status, 403, `${a} through a proxy`);
  }
  for (const a of ['mail', 'mail/message?id=1']) same([(await get(a, {})).status, (await get(a, {})).json], [403, { error: 'Missing X-Lyn-Studio header' }], `${a} without the header`);
  for (const a of ['live/send', 'schedules/run', 'mail/clear']) {
    same((await get(a)).status, 405, `${a} with GET`);
    same((await get(a)).headers.allow, 'POST', `${a} says what it takes`);
    same((await post(a, {}, { 'X-Lyn-Studio': '0' })).json, { error: 'Missing X-Lyn-Studio header' }, `${a} without the header`);
    same((await post(a, {}, { Origin: 'http://evil.example' })).status, 403, `${a} from another origin`);
    same((await post(a, {}, { 'X-Forwarded-For': '203.0.113.9' })).status, 403, `${a} through a proxy`);
    for (const wrong of ['[]', '"x"', '{', 'null']) same((await post(a, wrong)).status, 400, `${a} with ${wrong}`);
  }

  // The one connection
  for (const c of ['', '&connection=', '&connection=default']) {
    same((await get(`db/rows?table=effects${c}`)).status, 200, `db/rows${c}`);
    same([(await get(`db/tables?x=1${c}`)).status, (await get(`migrations?x=1${c}`)).status], [200, 200], `db/tables and migrations${c}`);
  }
  for (const c of ['other', 'Default', 'default ', 'app.sqlite']) for (const a of ['db/tables?', 'db/rows?table=effects&', 'migrations?']) {
    const r = await get(`${a}connection=${encodeURIComponent(c)}`);
    same([r.status, r.json], [404, { error: `No connection is called "${c}"` }], `${a} with ${JSON.stringify(c)}`);
  }
  for (const [a, body] of [['db/query', { sql: 'PRAGMA user_version = 3', allowWrite: true }], ['migrations/run', {}], ['migrations/rollback', {}]]) {
    same((await post(a, { ...body, connection: 'other' })).json, { error: 'No connection is called "other"' }, `${a} on another connection`);
    for (const c of [5, true, ['default'], {}]) same([(await post(a, { ...body, connection: c })).status, (await post(a, { ...body, connection: c })).json], [422, { error: '"connection" has to be text' }], `${a} with ${JSON.stringify(c)}`);
    for (const c of [null, '', 'default']) same((await post(a, { ...body, connection: c })).status, 200, `${a} with ${JSON.stringify(c)}`);
  }

  // -------------------------------------------------------------------------------------------------------------------
  // Live Hub
  // -------------------------------------------------------------------------------------------------------------------
  const live = async () => (await get('live')).json;
  same(await live(), { channels: [{ name: 'orders', pattern: false, subscribers: 0 }, { name: 'orders:*', pattern: true, subscribers: 0 }, { name: 'private', pattern: false, subscribers: 0 }],
    events: [], transport: 'memory', scope: 'process', history: 'all', payloads: true, error: null }, 'an app whose channels are still quiet');
  const newest = async () => (await live()).events[0];
  const sent = async body => (await post('live/send', body)).json;
  same(await sent({ channel: ' orders ', payload: '{"n": 9007199254740993, "b": 1, "a": "</script>\\u0000é"}' }), { ok: true, registered: true }, 'an event from the page');
  let e = await newest();
  same([e.channel, e.event, e.payload], ['orders', null, '{"n":9007199254740993,"b":1,"a":"</script>\\u0000é"}'], 'large numbers, the order of keys and odd characters stay');
  check(typeof e.id === 'number' && Math.abs(e.createdAt - Date.now() / 1000) < 60, 'with its number and time', JSON.stringify(e));
  for (const blank of [{}, { payload: null }, { payload: '' }, { payload: ' \t\r\n ' }]) { await sent({ channel: 'orders', ...blank }); same((await newest()).payload, 'null', `nothing to send: ${JSON.stringify(blank)}`); }
  for (const p of ['5', '"x"', '[1,2]', 'false']) { await sent({ channel: 'orders', payload: p }); same((await newest()).payload, p, `any JSON: ${p}`); }
  const count = (await live()).events.length;
  for (const p of ['{', 'x', '{"a":1}}', "{'a':1}", '1e400', '[-1e999]', '{"a":{"b":1e400}}', '[1,]', '\u00a0', '['.repeat(100) + ']'.repeat(100)]) {
    const r = await post('live/send', { channel: 'orders', payload: p });
    same([r.status, r.json], [422, { error: '"payload" isn\'t valid JSON' }], `not JSON: ${JSON.stringify(p).slice(0, 40)}`);
  }
  for (const p of [5, true, {}, ['x']]) same((await post('live/send', { channel: 'orders', payload: p })).json, { error: '"payload" has to be text' }, `a payload that is no text: ${JSON.stringify(p)}`);
  for (const c of [undefined, null, '', '  ']) same([(await post('live/send', { channel: c })).status, (await post('live/send', { channel: c })).json], [400, { error: 'A channel is required' }], `no channel: ${JSON.stringify(c)}`);
  for (const c of [true, {}, ['orders'], 'a\0b']) same((await post('live/send', { channel: c })).status, 422, `no name of a channel: ${JSON.stringify(c)}`);
  for (const c of ['orders:*', '*']) same([(await post('live/send', { channel: c })).status, (await post('live/send', { channel: c })).json], [422, { error: `"${c}" stands for many channels: write the name of one` }], `a pattern: ${c}`);
  same((await live()).events.length, count, 'and none of these was sent');
  for (const [c, r] of [['orders:7', true], ['private', true], ['private:7', false], ['order', false], ['orders,private', false], ['a*b', false]]) same(await sent({ channel: c }), { ok: true, registered: r }, `can a page follow ${c}?`);
  same((await live()).channels.map(c => [c.name, c.pattern]), [['orders', false], ['orders:*', true], ['private', false], ['a*b', false], ['orders,private', false], ['order', false], ['private:7', false], ['orders:7', false]], 'the app\'s own channels first, then those with an event, latest first');
  const kib = n => JSON.stringify('é'.repeat(n * 512 - 1)), long = kib(64);
  same([Buffer.byteLength(long), (await post('live/send', { channel: 'orders', payload: long })).status], [65536, 200], '64 KiB');
  same([(await post('live/send', { channel: 'orders', payload: `${long} ` })).status, (await post('live/send', { channel: 'orders', payload: `${'x'.repeat(65537)}` })).json], [422, { error: '"payload" is longer than 64 KiB' }], 'and one byte more, looked at before what it says');
  await sent({ channel: 'orders', payload: JSON.stringify(`a${'é'.repeat(4500)}`) });
  e = (await newest()).payload;
  same([Buffer.byteLength(e.slice(0, -1)), e.at(-1), e.includes('�')], [8192, '…', false], 'nine KiB are cut to eight, between two characters');
  await sent({ channel: 'orders', payload: JSON.stringify(`${'é'.repeat(4500)}`) });
  e = (await newest()).payload;
  same([Buffer.byteLength(e.slice(0, -1)), e.at(-1), e.includes('�')], [8191, '…', false], 'also where the limit is inside one');
  for (let i = 0; i < 60; i++) await call('/api/emit', { channel: 'orders', payload: { i } });
  e = (await live()).events;
  same([e.length, e[0].payload, e[49].payload, e.every((x, i) => !i || x.id < e[i - 1].id)], [50, '{"i":59}', '{"i":10}', true], 'the newest 50 of 60, latest first');
  for (let i = 0; i < 250; i++) await call('/api/emit', { channel: `room:${i}` });
  e = (await live()).channels;
  same([e.length, e[0].name, e[3].name, e[199].name], [200, 'orders', 'room:249', 'room:53'], 'at most 200 channels, their names without the spaces of the field');
  await call('/api/emit', { channel: 'orders', payload: { password: 'x', url: ADDRESS } });
  same((await newest()).payload, JSON.stringify({ password: 'x', url: ADDRESS }), 'an event is shown as it is');
  await call('/api/emit', { channel: 'orders', payload: { long: 'é'.repeat(200) } });
  e = JSON.parse((await newest()).payload);
  check(typeof e === 'string' && e.startsWith('{"long":"éé') && !e.includes('�'), 'JSON longer than its field arrives as text, cut between two characters', e);
  same((await sent({ channel: 'orders:1,2', payload: '1' })).registered, false, 'no page can follow a channel with a comma, whatever pattern it matches');
  // Who follows
  const streams = [];
  const follow = channels => new Promise(r => { const q = http.get({ host: '127.0.0.1', port: PORT, path: `/_lyn/live?stream=1&channels=${channels}`, agent: false, headers: { Accept: 'text/event-stream' } }, res => { res.on('data', () => {}); res.on('error', () => {}); r(res.statusCode); }); q.on('error', () => {}); streams.push(q); });
  same([await follow('orders'), await follow('orders,orders:1,orders:2'), await follow('orders:1')], [200, 200, 200], 'three pages follow');
  const followers = async () => Object.fromEntries((await live()).channels.slice(0, 3).map(c => [c.name, c.subscribers]));
  await until('the streams are counted', async () => (await followers()).orders === 2);
  same(await followers(), { orders: 2, 'orders:*': 2, private: 0 }, 'a page counts once for a pattern');
  streams.splice(1).forEach(q => q.destroy());
  await until('those that left aren\'t', async () => { const f = await followers(); return f.orders === 1 && f['orders:*'] === 0; }); // (one after the other)
  same(await followers(), { orders: 1, 'orders:*': 0, private: 0 }, 'and only while it is there');
  streams[0].destroy();

  // -------------------------------------------------------------------------------------------------------------------
  // Schedules
  // -------------------------------------------------------------------------------------------------------------------
  const tasks = async () => (await get('schedules')).json.tasks;
  const one = async name => (await tasks()).find(t => t.name === name);
  const go = async name => (await post('schedules/run', { id: (await one(name)).id })).json;
  const effects = what => sql(dir, `SELECT COUNT(*) FROM effects WHERE what LIKE '${what}'`);
  let list = (await get('schedules')).json;
  same(list.scope, 'shared', 'runs are in files, so other processes\' are there too');
  same(list.tasks.map(t => t.id), list.tasks.map((t, i) => `${i}:${t.name}`), 'an id is the place and the name');
  check(list.tasks.every(t => t.problem === null && t.running === false && t.lastRun === null && t.description === null && t.timezone === null), 'nothing ran yet, and nothing is wrong', JSON.stringify(list.tasks));
  same((await one('NEVER')).nextRun, null, 'the 31st of February doesn\'t come');
  let at = new Date((await one('NIGHTLY')).nextRun * 1000);
  same([at.getHours(), at.getMinutes(), at.getSeconds(), at > new Date(), at - new Date() <= 25 * 3600e3], [3, 0, 0, true, true], 'the next 3:00 by the clock of this computer');
  at = new Date((await one('FAILS')).nextRun * 1000);
  same([at.getMonth(), at.getDate(), at.getHours(), at.getFullYear() % 4], [1, 29, 0, 0], 'the next 29th of February, in a leap year');
  for (const [id, status, error] of [['99:NIGHTLY', 404, 'No task has this id'], ['NIGHTLY', 404, 'No task has this id'], ['1:NIGHTLY', 404, 'No task has this id'], ['00:NIGHTLY', 404, 'No task has this id'], ['0:nightly', 404, 'No task has this id'], [0, 404, 'No task has this id'], ['', 400, 'An id is required'], [null, 400, 'An id is required'], [undefined, 400, 'An id is required'], [true, 422, '"id" has to be text'], [['0'], 422, '"id" has to be text']]) {
    const r = await post('schedules/run', { id });
    same([r.status, r.json.error], [status, error], `Run now of ${JSON.stringify(id)}`);
  }
  let r = await go('NEVER');
  same([r.ok, r.status, r.error, typeof r.durationMs], [true, 'ran', null, 'number'], 'Run now of a task that is never due: it ran, whatever its RETURN-CODE is');
  same(String(r.durationMs).split('.')[1]?.length > 2, false, 'its time has two decimals at most');
  check(s.log.includes('printed by a task') && s.log.includes('and on stderr'), 'what it prints is in the server\'s log', s.log);
  same(await effects('never'), '1', 'it did its work once');
  let last = (await one('NEVER')).lastRun;
  same([last.status, last.durationMs, last.error, Math.abs(last.startedAt - Date.now() / 1000) < 60], ['ran', r.durationMs, null, true], 'its last run');
  const masked = `redis://${HIDDEN}@10.0.0.9:6379 said no: password=${HIDDEN} ${HIDDEN}`;
  r = await go('FAILS');
  same([r.ok, r.status, r.error], [false, 'failed', masked], 'one that fails says why, without passwords and without the spaces of the field');
  same((await one('FAILS')).lastRun.error, masked, 'also in the list');
  check(!all(studio(dir)).filter(f => fs.statSync(f).isFile()).some(f => /S3cr|hunter2|tok-1234/.test(fs.readFileSync(f, 'utf8'))), 'and in what is kept');
  r = await go('NO-WORDS');
  same([r.status, r.error], ['failed', 'The task failed'], 'one that fails without a word');
  const asked = Date.now();
  same([(await go('GOES-ON')).status, (await go('GOES-ON')).status, Date.now() - asked < 5000], ['ran', 'ran', true], 'a task is over when its process is, whatever it started goes on');
  // What ends a COBOL program ends the process of the task, not the server
  const before = s.log.length;
  const placed = (text, why) => new RegExp(`^.*/[\\w.-]+\\.lyncb:(\\d+): ${why}`);
  for (const [name, why, line] of [['CRASHES', "subscript of 'WS-CELL' out of bounds: 99999999$", 'MOVE "x" TO WS-CELL(WS-I)'], ['NO-FILE', '.*nothing\\.txt', 'OPEN INPUT IN-FILE']]) {
    r = await go(name);
    const [, file, n] = /^(.*\.lyncb):(\d+): /.exec(r.error) || [];
    same([r.ok, r.status, typeof r.durationMs, placed(r.error, why).test(r.error)], [false, 'failed', 'number', true], `${name} ends its process, and says why: ${r.error}`);
    check(file && fs.readFileSync(file, 'utf8').split('\n')[n - 1].includes(line), `${name}: the line of the statement`, r.error);
    same((await one(name)).lastRun, { startedAt: (await one(name)).lastRun.startedAt, status: 'failed', durationMs: r.durationMs, error: r.error }, `${name} in the list`);
  }
  same([(await go('CRASHES')).status, (await go('CRASHES')).status], ['failed', 'failed'], 'right after it ended it can run again');
  // ... and what the system ends can't say why
  r = await go('KILLED');
  same(r, { ok: false, status: 'failed', durationMs: null, error: 'The task ended its process (signal 9)' }, 'a task whose process is killed');
  same((await one('KILLED')).lastRun, { startedAt: (await one('KILLED')).lastRun.startedAt, status: 'failed', durationMs: null, error: "The task's process ended before it finished" }, 'and what the list says of it');
  same([(await go('KILLED')).status, (await one('KILLED')).running], ['failed', false], 'it isn\'t shown as running, and can run again');
  check(!s.log.slice(before).includes('the worker ended') && /\[lyn\] .*\.lyncb:\d+: subscript of/.test(s.log.slice(before)), 'the server went on, and its log says what went wrong', s.log.slice(before));
  same([(await go('OPEN-ONE')).status, await effects('left open')], ['ran', '0'], 'a transaction that it left open is undone');
  same((await go('NIGHTLY')).status, 'ran', 'and the next task writes again');
  // The same twice at once, and another one meanwhile
  const slow = (await one('SLOW')).id;
  let both = await Promise.all([post('schedules/run', { id: slow }), post('schedules/run', { id: slow }), sleep(700).then(() => one('SLOW')), post('schedules/run', { id: '0:NIGHTLY' }),
    sleep(700).then(() => fs.readdirSync(studio(dir, 'runs')).map(f => mode(studio(dir, 'runs', f))))]);
  same(both.slice(0, 2).map(x => [x.json.ok, x.json.status, x.json.error]).sort(), [[false, 'skipped', 'Not run: it is still running'], [true, 'ran', null]], 'the same one twice at once: one is skipped');
  check(both[4].length > 0 && both[4].every(m => m === '600'), 'the mark of a run is private', both[4]);
  same([both[2].running, both[2].lastRun, both[3].json.status], [true, null, 'ran'], 'it is shown as running, and another one runs meanwhile');
  same([await effects('slow'), (await one('SLOW')).running, (await one('SLOW')).lastRun.status], ['1', false, 'ran'], 'it had one effect, and is over');
  same([(await one('CRASHES')).lastRun.status, /nothing\.txt/.test((await one('NO-FILE')).lastRun.error)], ['failed', true], 'those that ended their process are still known after others ran');
  // Longer than the answer waits
  const { id } = await one('LONGER'), other = await serve(dir, PORT + 5, { env: { LYN_JOBS: 'off' } }), since = Date.now();
  r = await go('LONGER');
  same([r, Date.now() - since < 6900], [{ ok: true, status: 'running', durationMs: null, error: null }, true], 'a long one goes on after the answer');
  same([(await one('LONGER')).running, (await go('LONGER')).status], [true, 'skipped'], 'and is still running');
  const there = await ask(other, S + 'schedules/run', { method: 'POST', headers: X, body: JSON.stringify({ id }) });
  same([there.json.ok, there.json.status, there.json.error], [false, 'skipped', 'Not run: it is still running'], 'another server of the app doesn\'t run it meanwhile either');
  await other.stop();
  await until('it ends', async () => { const t = await one('LONGER'); return t.lastRun && !t.running; });
  last = await one('LONGER');
  same([last.running, last.lastRun.status, last.lastRun.durationMs > 6900, await effects('longer')], [false, 'ran', true, '1'], 'its result is in the list later');
  // Files
  same([mode(studio(dir)), mode(studio(dir, 'runs')), mode(studio(dir, 'locks'))], ['700', '700', '700'], 'the folders are private');
  same(all(studio(dir)).filter(f => fs.statSync(f).isFile() && mode(f) !== '600'), [], 'and so is each file');
  same(fs.readdirSync(studio(dir, 'runs')), [], 'the marks of runs that ended are gone');
  same(Object.keys(JSON.parse(fs.readFileSync(studio(dir, 'schedule.json')))).every(k => /^[0-9a-f]{40}$/.test(k)), true, 'schedule.json has a key for each task');
  const locks = fs.readdirSync(studio(dir, 'locks')).map(f => studio(dir, 'locks', f));
  for (const f of locks) { fs.rmSync(f); fs.mkdirSync(f); }
  r = await go('NIGHTLY');
  same([r.status, r.error], ['failed', 'Not run: its lock can\'t be opened, so it isn\'t known whether it is still running'], 'a lock that can\'t be opened is a failure');
  for (const f of locks) fs.rmdirSync(f);
  same((await go('NIGHTLY')).status, 'ran', 'and no longer one when it can');

  // -------------------------------------------------------------------------------------------------------------------
  // Sent Mail
  // -------------------------------------------------------------------------------------------------------------------
  const mails = async () => (await get('mail')).json.messages;
  const mail = async id => (await get(`mail/message?id=${encodeURIComponent(id)}`)).json;
  same((await get('mail')).json, { scope: 'shared', messages: [] }, 'no mail yet');
  same((await call('/api/mail', { to: 'Ann <ann@example.com>', subject: 'Grüße', text: `Sign in: https://shop.example/in?token=abc\n.\nBye` })).json, { sent: 1 }, 'a mail, which the relay took before it said an error at the end');
  let [m] = await mails();
  same([m.to, m.recipients, m.subject, m.transport, m.status, m.error], [['Ann <ann@example.com>'], 1, 'Grüße', 'smtp', 'sent', null], 'is in the list, without the spaces of its fields');
  check(/^\d{16}-[0-9a-f]{8}$/.test(m.id) && Math.abs(m.sentAt - Date.now() / 1000) < 60, 'with its id and time', JSON.stringify(m));
  let full = await mail(m.id);
  same([full.id, full.from, full.replyTo, full.cc, full.bcc, full.text, full.html, full.cut, full.attachments], [m.id, 'Shop <shop@example.com>', null, [], [], 'Sign in: https://shop.example/in?token=abc\n.\nBye', null, false, []], 'and whole');
  same(full.headers.map(h => h.name), ['Date', 'Message-ID', 'MIME-Version', 'Content-Type', 'Content-Transfer-Encoding'], 'with the headers of the message that went out');
  same((await call('/api/mail', { to: '"Ann \\"A\\" <x>, Lee" <ann@example.com>', subject: 'Quotes', text: 'x' })).json, { sent: 1 }, 'a name with quotes, a comma and an angle bracket');
  [m] = await mails();
  same([m.to, m.recipients], [['"Ann \\"A\\" <x>, Lee" <ann@example.com>'], 1], 'is one recipient');
  rcpt.length = 0;
  await call('/api/mail', { to: '"Jo <other@example.com>" <me@example.com>', subject: 'Quotes', text: 'x' });
  same(rcpt, ['RCPT TO:<me@example.com>'], 'an address in the name gets no mail');
  same((await call('/api/mail', { to: 'refused@example.com', subject: '', text: '' })).json, { sent: 0 }, 'one that the relay refuses');
  [m] = await mails();
  same([m.to, m.subject, m.status, m.error], [['refused@example.com'], '', 'failed', 'The mail wasn\'t sent'], 'is kept as failed');
  full = await mail(m.id);
  same([full.text, full.html, JSON.stringify(full).includes('S3cr')], [null, null, false], 'an empty text is none');
  check(!(await ask(s, S + `mail/message?id=${full.id}`, { headers: X })).headers['content-type'].includes('html'), 'and an answer is never a page');
  for (const to of ['no-address', '', 'a@b\r\nBcc: c@d']) await call('/api/mail', { to, subject: 'x', text: 'x' });
  await call('/api/mail', { to: 'a@example.com', subject: 'x\nBcc: b@example.com', text: 'x' });
  same((await mails()).length, 4, 'one that was never handed over isn\'t kept');
  await call('/api/odd-mail');
  full = await mail((await mails())[0].id);
  same([full.subject, full.cut, Buffer.byteLength(full.text) <= 256 * 1024 + 3, full.text.length > 80000, full.text.slice(0, 3), full.text.at(-1)], ['Grü', true, true, true, '���', '…'], 'a text longer than is kept, that isn\'t UTF-8, and a subject cut inside a character by its field');
  await call('/api/mail', { to: 'ann@example.com', subject: 'ü'.repeat(1400), text: `${'x'.repeat(256 * 1024)}` });
  full = await mail((await mails())[0].id);
  same([full.subject, full.text.length, full.cut], [`${'ü'.repeat(1000)}…`, 256 * 1024, false], 'a long subject is cut, and a text of exactly 256 KiB isn\'t');
  for (const id of ['../../.env', '../on', '/etc/passwd', '..%2f..%2f.env', `${m.id}.json`, m.id.slice(0, -1), `../mail/${m.id}`, '.', '*']) {
    r = await get(`mail/message?id=${encodeURIComponent(id)}`);
    check([404, 422].includes(r.status) && !/APP_KEY|machine/.test(r.text), `no mail is called ${JSON.stringify(id)}`, `${r.status} ${r.text}`);
  }
  same([(await get('mail/message?id=nothing')).status, (await get('mail/message?id=nothing')).json], [404, { error: 'This mail is no longer kept' }], 'one that is gone');
  same([(await get('mail/message')).status, (await get('mail/message?id=')).json], [400, { error: 'An id is required' }], 'and none');
  same([mode(studio(dir, 'mail')), fs.readdirSync(studio(dir, 'mail')).filter(f => mode(studio(dir, 'mail', f)) !== '600')], ['700', []], 'mails are private');
  // What another version or a full disk left there
  for (const [name, text] of [['9999999999999999-00000000.json', '{"half'], ['9999999999999998-00000000.json', '[]'], ['9999999999999997-00000000.json', '{"sentAt":"x"}'], ['9999999999999996-00000000.json', '']]) fs.writeFileSync(studio(dir, 'mail', name), text, { mode: 0o600 });
  same((await mails()).length, 6, 'files that can\'t be read are passed over');
  same((await get('mail/message?id=9999999999999999-00000000')).status, 404, 'also by their id');
  same([(await post('mail/clear')).json, await mails(), fs.readdirSync(studio(dir, 'mail'))], [{ ok: true }, [], []], 'Clear takes them all away');
  for (let i = 0; i < 60; i++) await call('/api/mail', { to: 'ann@example.com', subject: `Mail ${i}`, text: 'x' });
  list = await mails();
  same([list.length, list[0].subject, list[49].subject, fs.readdirSync(studio(dir, 'mail')).length], [50, 'Mail 59', 'Mail 10', 50], 'the last 50 of 60');
  for (let i = 0; i < 40; i++) await call('/api/mail', { to: 'ann@example.com', subject: `Long ${i}`, text: 'y'.repeat(300 * 1024) });
  list = fs.readdirSync(studio(dir, 'mail')).reduce((n, f) => n + fs.statSync(studio(dir, 'mail', f)).size, 0);
  check(list <= 8 * 1024 * 1024 && list > 7.5 * 1024 * 1024, 'and no more than 8 MiB', list);
  // One that is older than a day
  await post('mail/clear');
  await call('/api/mail', { to: 'ann@example.com', subject: 'Today', text: 'x' });
  const [today] = fs.readdirSync(studio(dir, 'mail')), old = `${(BigInt(today.slice(0, 16)) - 86401000000n).toString().padStart(16, '0')}-00000000.json`;
  fs.copyFileSync(studio(dir, 'mail', today), studio(dir, 'mail', old));
  same([(await mails()).map(x => x.subject), fs.existsSync(studio(dir, 'mail', old))], [['Today'], false], 'a mail older than a day goes');
  for (const [f, age] of [['0000000000000001-a.json.tmp.1.1', 120], ['0000000000000002-b.json.tmp.2.1', 0]]) { fs.writeFileSync(studio(dir, 'mail', f), '{'); fs.utimesSync(studio(dir, 'mail', f), Date.now() / 1000 - age, Date.now() / 1000 - age); }
  same([(await mails()).length, ...['0000000000000001-a.json.tmp.1.1', '0000000000000002-b.json.tmp.2.1'].map(f => fs.existsSync(studio(dir, 'mail', f)))], [1, false, true], 'and what a process left half written, not what one is writing');
  // A worker, a task
  await call('/api/push', { job: 'letter', subject: 'By a worker' });
  same((await run(['queue:work', dir, '--once'])).out.includes('1 job done'), true, 'queue:work sends one');
  await go('WRITES');
  same((await mails()).map(x => x.subject), ['From a task', 'By a worker', 'Today'], 'mails of other processes are there');

  // -------------------------------------------------------------------------------------------------------------------
  // Queue & Jobs says nothing secret either
  // -------------------------------------------------------------------------------------------------------------------
  await call('/api/push', { job: 'bytes' });
  await call('/api/push', { job: 'half' });
  await post('queue/work', {});
  r = (await get('queue')).json;
  const why = `redis://${HIDDEN}@10.0.0.9:6379 password=${HIDDEN} ${HIDDEN}`;
  same([r.jobs.map(j => j.lastError), r.progress.find(p => p.name === 'half').message], [[why], `at redis://${HIDDEN}@10.0.0.9:6379`], 'a job that waits for its next try, and one that says how far it is');
  await sql(dir, 'UPDATE lyn_jobs SET available_at = 0, max_attempts = attempts + 1');
  await post('queue/work', {});
  r = await get('queue');
  same([r.json.failed.map(j => j.error_message), r.json.progress.find(p => p.name === 'bytes').error, /S3cr|tok-1234|a b'/.test(r.text)], [[why], why, false], 'one that failed for good');

  await call('/api/fails');
  r = await get('profiler');
  check(r.json.entries.some(e => e.path === '/api/fails') && !/S3cr|hunter2|tok-1234/.test(r.text), 'nor does the profiler', JSON.stringify(r.json.entries.find(e => e.path === '/api/fails')));
  const entry = async url => { await ask(s, url, { headers: { 'X-From': ADDRESS } }); return (await get('profiler')).json.entries.find(e => e.path === url); };
  let seen = await entry('/api/tells');
  same([seen.response.preview, Object.entries(seen.headers).find(([k]) => /^x-from$/i.test(k))[1]],
    [{ up: `redis://${HIDDEN}@10.0.0.9:6379`, q: `password=${HIDDEN}`, to: 'ann@x.example' }, `redis://${HIDDEN}@10.0.0.9:6379`], 'nor do the answer and the headers of the request, and JSON stays JSON');
  same((await entry('/api/says')).response.preview, `at redis://${HIDDEN}@10.0.0.9:6379`, 'nor an answer that is text');
  seen = (await entry('/api/long')).queries;
  same(seen.map(q => [[...q.sql].length, q.sql.endsWith('é… (cut at 100,000 characters)'), q.bindings[0]]), [[100029, true, HIDDEN]], 'of a long statement the start is kept, and no value of a statement that isn\'t kept whole');
  const began = Date.now();
  same([(await entry('/api/odd-sql')).queries.map(q => q.bindings[0]), Date.now() - began < 2000], [[HIDDEN, 'plain'], true], 'a statement that is made to be slow is read in no time, and nothing of it is shown');

  // -------------------------------------------------------------------------------------------------------------------
  // No way to another site by a redirect with an address from outside
  // -------------------------------------------------------------------------------------------------------------------
  for (const to of ['//other.example', '\x01//other.example', '\x1f/\\other.example', '/\x01/other.example', '/\t/other.example', '/\n/other.example', '/\r\n/other.example', '/\\other.example', '\\\\other.example', '/\t\\other.example', '\t//other.example', ' //other.example', 'http:/other.example', 'http:other.example',
    'https://other.example', 'other.example', 'javascript:alert(1)', '/\0/other.example', '/x\r\nLocation: https://other.example']) {
    const { headers } = await ask(s, `/away?to=${encodeURIComponent(to)}`), where = headers.location;
    check(where === undefined || new URL(where, 'http://this.example/away').origin === 'http://this.example', `a redirect to ${JSON.stringify(to)} stays here`, where);
  }
  same((await ask(s, '/away?to=/tea%3Fa=1')).headers.location, '/tea?a=1', 'one to a page of this site goes there');
  // The bytes on the line: ASCII alone, one Location, nothing after it (a low byte of U+012F is a slash, of U+010A a line break)
  for (const [to, want] of [['/%C4%8D', '/%C4%8D'], ['/%C4%AF/other.example', '/%C4%AF/other.example'], ['/%C4%8D%C4%8A', '/%C4%8D%C4%8A'], ['%C4%8D%C4%8A', undefined], ['%C4%AF%C4%AFother.example', undefined],
    ['/%F0%9F%8D%B5%3Fq=%C3%A9%26r=%2525', '/%F0%9F%8D%B5?q=%C3%A9&r=%25'], ['/two%20words', '/two%20words'], ['/%FF%C2%85x', '/%FF%C2%85x'], [`/a${'%C4%8D'.repeat(60)}`, `/a${'%C4%8D'.repeat(49)}`]]) {
    const bytes = await new Promise((r, f) => { const c = net.connect(s.port, '127.0.0.1'); let all = ''; c.on('data', d => all += d.toString('latin1')); c.on('error', f); c.on('close', () => r(all)); c.end(`GET /away?to=${to} HTTP/1.1\r\nHost: 127.0.0.1:${s.port}\r\n\r\n`); });
    const [head, body] = bytes.split('\r\n\r\n');
    same([head.split('\r\n').filter(l => /^location:/i.test(l)), /^[\x20-\x7e\r\n]*$/.test(head), want === undefined || body === ''], [want === undefined ? [] : [`Location: ${want}`], true, true], `the address of a redirect to ${to.slice(0, 40)} as it is sent`);
  }

  // -------------------------------------------------------------------------------------------------------------------
  // After a restart, and without a change by all this reading
  // -------------------------------------------------------------------------------------------------------------------
  const schema = await sql(dir, 'SELECT group_concat(sql) FROM sqlite_master'), mine = await mails(), runs = (await tasks()).map(t => t.lastRun);
  fs.writeFileSync(path.join(dir, 'ui/pages/Index.lyncb'), FILES['ui/pages/Index.lyncb'].replace('Home', 'Other'));
  await until('the server starts again', async () => (await ask(s, '/')).text.includes('Other'));
  same([await mails(), (await tasks()).map(t => t.lastRun)], [mine, runs], 'mails and runs are there after a restart');
  same((await live()).events, [], 'events aren\'t: they are in memory');
  for (const a of ['live', 'schedules', 'mail', `mail/message?id=${mine[0].id}`, 'db/tables', 'db/rows?table=effects', 'migrations', 'queue', 'diagnostics', 'profiler']) await get(a);
  same(await sql(dir, 'SELECT group_concat(sql) FROM sqlite_master'), schema, 'reading changes no table');
  r = (await get('profiler')).text;
  same(/studio|"orders"/.test(r), false, 'Studio\'s own requests aren\'t in the profiler');
  // A task that was removed is forgotten, and one that moved is still itself
  fs.writeFileSync(path.join(dir, 'ui/Tasks.lyncb'), TASKS.replace('*> @Scheduled("0 0 31 2 *")\n', ''));
  await until('the task is gone', async () => !(await tasks()).some(t => t.name === 'NEVER'));
  same((await one('FAILS')).lastRun.error, masked, 'a task that moved up keeps its last run');
  const size = Object.keys(JSON.parse(fs.readFileSync(studio(dir, 'schedule.json')))).length;
  await go('NIGHTLY');
  same(Object.keys(JSON.parse(fs.readFileSync(studio(dir, 'schedule.json')))).length, size - 1, 'the one that is gone is forgotten');
  fs.writeFileSync(studio(dir, 'schedule.json'), '{"half');
  same((await one('FAILS')).lastRun, null, 'a file that can\'t be read is no error');
  same([(await go('NIGHTLY')).status, (await tasks())[0].lastRun.status], ['ran', 'ran'], 'and is written again');

  // -------------------------------------------------------------------------------------------------------------------
  // Diagnostics: each file
  // -------------------------------------------------------------------------------------------------------------------
  r = (await get('diagnostics')).json;
  same([r.files, r.problems, r.checked], [3, [], ['ui/Api.lyncb', 'ui/Tasks.lyncb', 'ui/pages/Index.lyncb'].map(file => ({ file, errors: 0, warnings: 0 }))], 'every file that was looked at');
  fs.writeFileSync(path.join(dir, 'ui/Two.lyncb'), program('Two', none, '           MOVE 1 TO WS-NOWHERE\n           RETURN ( <p>x</p> ).'));
  r = await until('the mistakes', async () => { const j = (await get('diagnostics')).json; return j.problems.length && j; });
  same([r.checked.length, r.checked[0].file, r.checked[0].errors, r.checked.slice(1).map(c => c.errors)], [4, 'ui/Two.lyncb', r.problems.filter(p => p.file === 'ui/Two.lyncb').length, [0, 0, 0]], 'the one with mistakes first');
} finally { await s.stop(); }

// ---------------------------------------------------------------------------------------------------------------------
// The scheduler itself: once a minute, and Run now doesn't take its turn. A task that ends its process ends the one
// that answers visitors: another one starts, which doesn't run the task again in this minute, and runs the others.
// ---------------------------------------------------------------------------------------------------------------------
dir = app('activity-minute', { ...FILES, '.env': `APP_KEY=0123456789abcdef0123456789abcdef\nAPI_TOKEN=${TOKEN}\n`,
  'ui/A.lyncb': [task('ENDS-IT', '* * * * *', `${note('ends it')}\n${CRASH[0]}`, CRASH[1]), task('GIVES-UP', '* * * * *', `           CALL "LYN-RPC-THROW" USING "no"`), task('LEAVES-ONE', '* * * * *', `           CALL "LYN-DB-EXEC" USING "BEGIN" "[]"\n${note('half')}`)].join('\n') }, DATABASE);
const minutes = () => Math.floor(Date.now() / 60000);
if (Date.now() % 60000 > 45000) await sleep(61000 - Date.now() % 60000); // the whole of it in one minute, if possible
const from = minutes();
s = await serve(dir, PORT);
try {
  const one = async name => (await get('schedules')).json.tasks.find(t => t.name === name);
  await until('the server starts again after the task', () => s.log.includes('the worker ended'));
  const first = await until('the scheduler runs the others', async () => { const t = await one('MINUTE'); return t.lastRun && !t.running && t; });
  same([first.lastRun.status, first.running], ['ran', false], 'a run of the scheduler is in the list');
  await until('all of them', async () => (await one('GIVES-UP')).lastRun && (await one('LEAVES-ONE')).lastRun);
  same([(await one('GIVES-UP')).lastRun.error, (await one('LEAVES-ONE')).lastRun.status, /ui\/A\.lyncb:\d+: subscript of 'WS-CELL' out of bounds/.test((await one('ENDS-IT')).lastRun.error)], ['no', 'ran', true], 'each with its own end');
  same(await sql(dir, "SELECT COUNT(*) FROM effects WHERE what = 'half'"), '0', 'a transaction that one leaves open reaches no other');
  await sleep(3000);
  const ends = Number(await sql(dir, "SELECT COUNT(*) FROM effects WHERE what = 'ends it'")), many = minutes() - from + 1;
  check(ends >= 1 && ends <= many && s.log.split('the worker ended').length - 1 <= many, 'the one that ended the server\'s process ran once in the minute', `${ends} times in ${many} minutes\n${s.log}`);
  same((await ask(s, '/')).status, 200, 'and visitors get their pages');
  same((await post('schedules/run', { id: first.id })).json.status, 'ran', 'Run now in the minute it ran in');
  check(Number(await sql(dir, "SELECT COUNT(*) FROM effects WHERE what = 'minute'")) >= 2, 'both had their effect');
  check((await one('MINUTE')).lastRun.startedAt >= first.lastRun.startedAt, 'the last one is shown');
  await call('/api/mail', { to: 'ann@example.com', subject: 'Logged', text: 'x' });
  same((await get('mail')).json.messages.map(m => [m.transport, m.status, m.error]), [['log', 'logged', null]], 'a mail that is only written down');
} finally { await s.stop(); }

// ---------------------------------------------------------------------------------------------------------------------
// A database that can't be read
// ---------------------------------------------------------------------------------------------------------------------
const damage = (text, of = dir) => run(['-batch', path.join(of, 'database/app.sqlite'), '.timeout 5000', '.dbconfig defensive off', `PRAGMA writable_schema = ON; ${text}`], { bin: 'sqlite3' });
await damage(`INSERT INTO sqlite_master (type, name, tbl_name, rootpage, sql) VALUES ('table', 'ghost', 'ghost', 0, 'CREATE VIRTUAL TABLE ghost USING "${TOKEN}"(a)');`);
s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
try {
  same((await get('db/tables')).json.tables.find(t => t.name === 'ghost').error, `no such module: ${HIDDEN}`, 'a table that can\'t be read says why, without the secret in it');
  same([(await get('db/rows?table=ghost')).status, (await get('db/rows?table=ghosts')).status], [500, 404], 'its rows are an error of the server, those of an unknown table aren\'t there');
  await damage("INSERT INTO sqlite_master (type, name, tbl_name, rootpage, sql) VALUES ('table', 'half', 'half', 0, 'CREATE TABLE half ('); PRAGMA schema_version = 4242;");
  const broken = await get('db/tables');
  same([broken.status, /malformed database schema/.test(broken.json.error)], [500, true], 'a database that can\'t be read isn\'t an empty one');
  const down = (await get('overview')).json;
  same([down.dbConnected, down.dbDriver, down.tablesCount, down.pagesCount > 0], [false, 'sqlite', 0, true], 'the overview still comes, and says that the database is not there');
  const why = 'malformed database schema (half) - incomplete input';
  const kit = await get('ui/catalog');
  same([kit.status, kit.json.catalog?.length > 0, kit.json.tables], [200, true, []], 'components can be added without the database');
  for (const a of ['db/rows?table=users', 'migrations', 'queue', 'impersonation']) { const r = await get(a); same([r.status, r.json.error], [500, why], `nor for ${a}`); }
  for (const [a, body] of [['queue/work', {}], ['queue/retry', { all: true }], ['queue/forget', { id: 1 }], ['impersonation/start', { id: 1 }], ['migrations/run', {}]]) { const r = await post(a, body); same([r.status, r.json.error], [500, why], `nor for ${a}`); }
  for (const a of ['rbac', 'rbac/inspect?userId=1']) { const r = await ask(s, `/_lyn/admin/api/${a}`, { headers: { 'X-Lyn-Admin': '1' } }); same([r.status, r.json.error], [503, NOBODY], `nor for ${a} of the console`); }
  for (const [a, body] of [['login', { email: 'ann@example.com', password: 'long-enough' }], ['dev-login', { id: 1 }], ['export.csv?table=users']]) { const r = await ask(s, `/_lyn/admin/api/${a}`, { method: body ? 'POST' : 'GET', headers: { 'X-Lyn-Admin': '1', 'Content-Type': 'application/json' }, body: body && JSON.stringify(body) }); same([r.status, r.json?.error], [503, NOBODY], `nor for ${a} of the console`); }
  await damage("DELETE FROM sqlite_master WHERE name = 'half'; PRAGMA schema_version = 4243;");
  same([(await get('overview')).json.dbConnected, (await get('queue')).status, (await ask(s, '/_lyn/admin/api/rbac', { headers: { 'X-Lyn-Admin': '1' } })).status], [true, 200, 200], 'when it is well again, so is all of that, without a restart');
} finally { await s.stop(); }

// The console of an app with accounts asks for a sign-in. A database that can't say whether there are any is no app without:
// the console stays shut, also for the developer at this computer, and says why.
{
  const own = app('activity-accounts', { '.env': 'APP_KEY=0123456789abcdef0123456789abcdef\n', 'ui/pages/Index.lyncb': FILES['ui/pages/Index.lyncb'] }, DATABASE);
  fs.mkdirSync(path.join(own, 'database'));
  await sql(own, "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, email TEXT, role TEXT, password_hash TEXT); INSERT INTO users VALUES (1, 'Ada', 'ada@example.com', 'admin', '')");
  let more = {};
  const console_ = (a, body, cookie = '') => ask(s, `/_lyn/admin${a}`, { method: body ? 'POST' : 'GET', headers: { 'X-Lyn-Admin': '1', 'Content-Type': 'application/json', ...(cookie && { Cookie: cookie }), ...more }, body: body && JSON.stringify(body) });
  const each = async cookie => { const out = []; for (const [a, body] of [['schema'], ['docs'], ['invoke', { id: 'x' }], ['rbac']]) { const r = await console_(`/api/${a}`, body, cookie); out.push([r.status, r.json.error]); } return out; };
  const title = async () => /<title>(.*?) —/.exec((await console_('')).text)?.[1];
  const all4 = (...x) => [x, x, x, x];
  // The database's own words are for the developer at this computer: somebody elsewhere, who may sign in with the password, only reads that it can't be read
  for (const [where, env, headers] of [['in development', {}, {}], ['on a server', { APP_ENV: 'production' }, {}], ['in development, through a tunnel', { LYN_ADMIN_PASSWORD: 'a-password-from-the-settings' }, { 'X-Forwarded-For': '192.0.2.7' }]]) {
    const local = where === 'in development';
    more = headers;
    s = await serve(own, PORT, { env: { LYN_JOBS: 'off', ...env } });
    try {
      const cookie = local ? (await console_('/api/dev-login', { id: 1 })).cookie : '', open = [[200, undefined], [200, undefined], [404, "Unknown admin action 'x'"], [200, undefined]];
      same([await title(), await each()], ['Sign In', all4(401, 'Unauthenticated')], `${where}: an app with accounts asks for a sign-in`);
      if (cookie) same(await each(cookie), open, 'and lets in who has signed in');
      await damage("INSERT INTO sqlite_master (type, name, tbl_name, rootpage, sql) VALUES ('table', 'half', 'half', 0, 'CREATE TABLE half ('); PRAGMA schema_version = 4242;", own);
      const password = !!env.LYN_ADMIN_PASSWORD; // which needs no account
      same([await title(), await each()], password ? ['Sign In', all4(401, 'Unauthenticated')] : ['Access Denied', all4(503, NOBODY)], `${where}: a database that can't be read lets nobody in`);
      if (!password) check(/SQL: malformed database schema \(half\)/.test(s.log), 'the terminal has the reason', s.log.slice(-400));
      if (cookie) same(await each(cookie), all4(503, NOBODY), 'nor who has signed in');
      await damage("DELETE FROM sqlite_master WHERE name = 'half'; PRAGMA schema_version = 4243;", own);
      same([await title(), await each()], ['Sign In', all4(401, 'Unauthenticated')], `${where}: as before when it is well again`);
      if (cookie) same(await each(cookie), open, 'the sign-in from before too');
    } finally { await s.stop(); }
  }
  more = {};
  // Accounts that the app's own sign-in finds: a view, a name in another case, one with a hyphen, and an id of another name
  for (const [what, auth, make] of [
    ['a view', undefined, 'CREATE VIEW users AS SELECT * FROM people'],
    ['a name in another case', undefined, 'CREATE TABLE Users AS SELECT * FROM people'],
    ['a name with a hyphen', { table: 'my-users', id: 'user-id' }, 'CREATE TABLE "my-users" AS SELECT 70 AS id, id AS "user-id", name, email, role, password_hash FROM people'],
  ]) {
    const named = app('activity-named', { '.env': 'APP_KEY=0123456789abcdef0123456789abcdef\n', 'ui/pages/Index.lyncb': FILES['ui/pages/Index.lyncb'] }, { ...DATABASE, ...(auth && { auth }) });
    fs.mkdirSync(path.join(named, 'database'));
    await sql(named, `CREATE TABLE people (id INTEGER PRIMARY KEY, name TEXT, email TEXT, role TEXT, password_hash TEXT); INSERT INTO people VALUES (7, 'Ada', 'ada@example.com', 'admin', ''); ${make}`);
    s = await serve(named, PORT, { env: { LYN_JOBS: 'off' } });
    try {
      const r = await console_('/api/dev-login', { id: 7 });
      same([await title(), (await console_('/api/schema')).status, r.status, r.json.user?.id, (await console_('/api/schema', undefined, r.cookie)).status], ['Sign In', 401, 200, 7, 200], `accounts in ${what} are accounts`);
    } finally { await s.stop(); }
  }
  s = await serve(app('activity-named', { '.env': 'APP_KEY=0123456789abcdef0123456789abcdef\n', 'ui/pages/Index.lyncb': FILES['ui/pages/Index.lyncb'] }, { ...DATABASE, auth: { table: 'a"b' } }), PORT, { env: { LYN_JOBS: 'off' } });
  try { same([await title(), (await console_('/api/schema')).status], ['Sign In', 401], 'a name that no table can be read by is not an app without accounts'); } finally { await s.stop(); }
}

// The process of Run now, when the app was broken meanwhile
{
  const broken = app('activity-broken', { 'ui/Work.lyncb': task('ONCE', '0 0 1 1 *', '           MOVE 1 TO WS-NOWHERE') });
  const r = spawnSync(LYNCB, ['schedule:run', '0:ONCE', broken, '--studio'], { stdio: ['ignore', 'pipe', 'pipe', 'pipe'] }), said = JSON.parse(String(r.output[3]));
  same([said.status, said.durationMs, said.error.startsWith("The app doesn't compile: ") && said.error.includes('WS-NOWHERE')], ['failed', null, true], 'a task whose app doesn\'t compile says so');
}

// ---------------------------------------------------------------------------------------------------------------------
// When nothing is kept
// ---------------------------------------------------------------------------------------------------------------------
const kept = () => all(studio(dir, 'mail')).filter(f => f.endsWith('.json')).length;
const mailed = async subject => (await call('/api/mail', { to: 'ann@example.com', subject, text: 'x' })).json.sent;
const on = (until, machine = hostname(), where = studio(dir)) => { fs.mkdirSync(where, { recursive: true, mode: 0o700 }); fs.chmodSync(where, 0o700); fs.writeFileSync(path.join(where, 'on.json'), JSON.stringify({ machine, until }), { mode: 0o600 }); };
const now = () => Math.floor(Date.now() / 1000);
const work = async subject => { await call('/api/push', { job: 'letter', subject }); return (await run(['queue:work', dir, '--once'])).out; };

dir = app('activity-off', { ...FILES, '.env': FILES['.env'].replace('MAIL_DRIVER=smtp', 'MAIL_DRIVER=log') }, DATABASE);
s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
try {
  let file = JSON.parse(fs.readFileSync(studio(dir, 'on.json')));
  same([file.machine, Math.abs(file.until - now() - 86400) < 60], [hostname(), true], 'the dev server says that Studio is used here, for a day');
  await mailed('One');
  same(kept(), 1, 'a mail is kept');
  on(now() + 1000);
  await get('live');
  file = JSON.parse(fs.readFileSync(studio(dir, 'on.json')));
  check(file.until > now() + 86000, 'a request to Studio makes it a day again');
  on(now() + 1000);
  await get('live', { 'X-Forwarded-For': '203.0.113.9' });
  same(JSON.parse(fs.readFileSync(studio(dir, 'on.json'))).until < now() + 1001, true, 'one that is refused doesn\'t');
  // Copied from another computer: this one keeps nothing, and leaves what is there
  on(now() + 1000, 'another-computer');
  await work('Two');
  same(kept(), 1, 'on another computer nothing is kept, and nothing deleted');
  for (const text of ['', '[]', '{"machine":5}', '{']) { fs.writeFileSync(studio(dir, 'on.json'), text); await work('Two'); same(kept(), 1, `nor when on.json says ${text || 'nothing'}`); }
  on(now() - 1);
  await work('Three');
  same([kept(), fs.readdirSync(studio(dir, 'mail'))], [0, []], 'when the day is over, what was there goes');
  fs.rmSync(studio(dir, 'on.json'));
  await work('Four');
  same(kept(), 0, 'without on.json nothing is kept');
  on(now() + 1000);
  fs.chmodSync(studio(dir), 0o755);
  await work('Five');
  same(kept(), 0, 'nor in a folder that others can open');
  fs.chmodSync(studio(dir), 0o700);
  await work('Six');
  same(kept(), 1, 'the same worker, when all is as it should be');
  await get('live');
  // A folder that can't be written in
  fs.chmodSync(studio(dir, 'mail'), 0o500);
  same([await mailed('Seven'), kept()], [1, 1], 'a mail goes out when it can\'t be kept');
  fs.chmodSync(studio(dir, 'mail'), 0o700);
  fs.rmSync(studio(dir), { recursive: true });
  fs.writeFileSync(studio(dir), 'a file');
  same([await mailed('Eight'), (await get('mail')).json, (await get('schedules')).json.scope], [1, { scope: 'process', messages: [] }, 'process'], 'nor where a file is in the way');
  const nightly = (await post('schedules/run', { id: '0:NIGHTLY' })).json;
  same([nightly.status, (await get('schedules')).json.tasks[0].lastRun], ['ran', null], 'a task runs without being written down');
  fs.rmSync(studio(dir));
  fs.mkdirSync(path.join(dir, 'elsewhere'), { mode: 0o700 });
  on(now() + 1000, hostname(), path.join(dir, 'elsewhere'));
  fs.symlinkSync(path.join(dir, 'elsewhere'), studio(dir));
  await mailed('Nine');
  same(fs.readdirSync(path.join(dir, 'elsewhere')), ['on.json'], 'nor through a link to somewhere else');
  fs.unlinkSync(studio(dir));
} finally { await s.stop(); }
on(now() + 1000);
fs.rmSync(studio(dir, 'mail'), { recursive: true, force: true });
s = await serve(dir, PORT, { env: { LYN_JOBS: 'off', APP_ENV: 'production' } });
try {
  same([(await get('mail')).status, await mailed('Ten'), kept()], [404, 1, 0], 'in production no mail is kept');
  await call('/api/push', { job: 'letter', subject: 'Eleven' });
  await run(['queue:work', dir, '--once'], { env: { APP_ENV: 'production' } });
  same([kept(), JSON.parse(fs.readFileSync(studio(dir, 'on.json'))).until < now() + 1001], [0, true], 'also by a worker, and nobody is asked to');
} finally { await s.stop(); }
// A database in memory
dir = app('activity-memory', { ...FILES, '.env': '' }, { database: ':memory:' });
s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
try {
  const r = (await post('schedules/run', { id: '0:NIGHTLY' })).json;
  same([r.status, /in memory/.test(r.error)], ['skipped', true], 'a task isn\'t run where it would find another database');
  const worker = await run(['queue:work', dir, '--once']);
  same([worker.code, /keeps its database in memory/.test(worker.out)], [1, true], 'nor would a worker beside the server find its jobs');
  await call('/api/push', { job: 'half' });
  const q = await post('queue/work', {});
  same([q.status, q.json.processed, q.json.stats.pending], [200, 1, 0], 'Studio works on the queue of this server');
} finally { await s.stop(); }
dir = app('activity-no-database', { 'ui/pages/Index.lyncb': FILES['ui/pages/Index.lyncb'], 'ui/Tasks.lyncb': `${task('NIGHTLY', '0 3 * * *', '           CONTINUE')}\n${task('CLEARS', '0 0 1 1 *', '           CALL "SYSTEM" USING "rm -r .lyn-cache/studio"')}` }, { database: undefined });
s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
try {
  const [t] = (await get('schedules')).json.tasks;
  same((await post('schedules/run', { id: t.id })).json.status, 'ran', 'an app without a database runs its tasks');
  for (let i = 0; i < 2; i++) same((await post('schedules/run', { id: '1:CLEARS' })).json.status, 'ran', 'one that deletes the files Studio keeps for its runs is answered as any other');
  same([(await get('schedules')).status, (await post('schedules/run', { id: t.id })).json.status], [200, 'ran'], 'and the next one runs');
} finally { await s.stop(); }
await new Promise(r => relay.close(r));
done('Studio\'s Activity pages');
