// Jobs and tasks that go wrong: what a page may read of a job that failed, and an app with a task whose time can't be read.
// node tests/test_jobs.mjs
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { app, ask, check, done, ports, program, run, same, serve, sleep } from './lib.mjs';

const PORT = await ports(), KEY = 'an-app-key-of-more-than-32-characters';
const none = '       01 WS-N               PIC 9(6)    VALUE 0.', back = '\n           GOBACK.';
const files = {
  '.env': `APP_KEY=${KEY}\nAPI_TOKEN=key-in-env-77\n`,
  'ui/pages/Index.lyncb': program('Index', '       01 WS-JOBS            PIC X(32000) VALUE "[]" IS JSON.', `           CALL "LYN-QUEUE-LIST" USING WS-JOBS
           RETURN ( <ul>{WS-JOBS.map((j) => (<li key={j.id}>{j.type}: {j.status} [{j.last_error}] {j.public_error}</li>))}</ul> ).`),
  'ui/api.lyncb': [
    program('BREAKS', '       01 WS-CELL            PIC X OCCURS 3 TIMES VALUE SPACE.\n       01 WS-I               PIC 9(4)    VALUE 700.', `           MOVE "x" TO WS-CELL(WS-I)${back}`, '*> @Job("breaks")\n'),
    program('SAYS-NO', none, `           CALL "LYN-RPC-THROW" USING "Only 5 letters a day"${back}`, '*> @Job("says_no")\n'),
    program('TALKS', none, `           CALL "LYN-RPC-THROW" USING "redis://app:S3cr/et@1@cache.example password=hunter2 ${'x'} /cb?next=%2Fr%3Ftoken%3Dabc123 key-in-env-77"${back}`, '*> @Job("talks")\n'),
    program('START-UP', none, `           CALL "LYN-DB-EXEC" USING "INSERT INTO nowhere (password, note) VALUES ('hunter2', 'app:S3cr/et@1@db')" "[]"
           CALL "LYN-RPC-THROW" USING "started with password=hunter2"${back}`, '*> @Init\n'),
    program('WRITES', none, `           CONTINUE${back}`, '*> @Job("writes")\n'),
    program('WRONG-TIME', none, `           CONTINUE${back}`, '*> @Scheduled("61 * * * *")\n'),
    program('EACH-MINUTE', none, `           CONTINUE${back}`, '*> @Scheduled("* * * * *")\n'),
  ].join('\n'),
};
const TIME = '@Scheduled("61 * * * *") isn\'t a time, so it never runs';
for (const env of [{}, { APP_ENV: 'production' }]) {
  const where = env.APP_ENV || 'development', dir = app('jobs', files, { database: 'database/app.sqlite' });
  const s = await serve(dir, PORT, { env });
  try {
    let text = '';
    await run(['-batch', path.join(dir, 'database/app.sqlite'), '.timeout 5000', `INSERT INTO lyn_jobs (type, payload, available_at, created_at, updated_at) VALUES ${['breaks', 'says_no', 'nobody', 'writes', 'talks'].map(t => `('${t}', '[]', 1, 1, 1)`)}`], { bin: 'sqlite3' });
    for (let i = 0; i < 100 && !(/writes: completed/.test(text) && (text.match(/pending \[\S/g) || []).length === 4); i++) { await sleep(100); text = await ask(s, '/').then(r => r.text, () => ''); } // (the job that breaks ends the process that serves: another one starts)
    const said = Object.fromEntries([...text.matchAll(/<li[^>]*>(\w+): (\w+) \[(.*?)\] (.*?)<\/li>/g)].map(m => [m[1], m.slice(2)]).sort());
    delete said.talks;
    same(said, { breaks: ['pending', 'The job failed', ''], nobody: ['pending', 'The job failed', ''], says_no: ['pending', 'Only 5 letters a day', ''], writes: ['completed', '', ''] },
      `${where}: a page reads that a job failed, and why only when the program says it to visitors`);
    const lines = s.log.split('\n').filter(l => l.startsWith('[lyn]')).join('\n');
    check(!/hunter2|S3cr|abc123|key-in-env-77/.test(lines), 'no password in the terminal: of a job, a statement, @Init', lines);
    check(/\(talks\): redis:\/\/•+@cache\.example password=•+ x \/cb\?next=•+ •+/.test(lines) && /@Init APP-START-UP: started with password=•+/.test(lines) && /SQL: no such table: nowhere in: INSERT INTO nowhere/.test(lines), 'the rest of the message is there', lines);
    check(/ui\/api\.lyncb:\d+: subscript/.test(s.log) && /No program has/.test(s.log), 'the terminal has the reason', s.log);
    if (!env.APP_ENV) {
      const all = JSON.stringify((await ask(s, '/_lyn/studio/api/queue')).json);
      check(/subscript/.test(all) && /No program has/.test(all) && /Only 5 letters/.test(all), 'and Studio', all.slice(0, 1500));
      const tasks = (await ask(s, '/_lyn/studio/api/schedules')).json.tasks;
      same(tasks.map(t => [t.name, !!t.problem, !!t.nextRun]), [['WRONG-TIME', true, false], ['EACH-MINUTE', false, true]], 'Studio: the task whose time can\'t be read says so, the other one has its next run');
      const found = (await ask(s, '/_lyn/studio/api/diagnostics')).json.problems;
      check(found.length === 1 && found[0].file === 'ui/api.lyncb' && found[0].message.includes(TIME), 'Studio\'s Diagnostics too', JSON.stringify(found));
    }
    check(new RegExp('\\[lyn\\] ui/api\\.lyncb:\\d+: @Scheduled\\("61').test(s.log), `${where}: the start names the file and the line`, s.log);
  } finally { await s.stop(); }
  same((await run(['-batch', path.join(dir, 'database/app.sqlite'), "SELECT type || ' ' || public_error FROM lyn_jobs WHERE public_error <> '' AND type <> 'talks'"], { bin: 'sqlite3' })).out.trim(), 'says_no Only 5 letters a day', 'kept beside the reason');
}
const dir = path.join(path.dirname(app('jobs-none', {})), 'jobs');
const list = await run(['schedule:list', dir]), wrong = await run(['check', dir]);
check(/WRONG-TIME\s+61 \* \* \* \*\s+\(isn't a time: it never runs\)/.test(list.out) && /EACH-MINUTE\s+\* \* \* \* \*\n/.test(list.out), 'schedule:list says it', list.out);
check(wrong.code !== 0 && wrong.out.includes(TIME), 'lyncb check fails on it', wrong.out);

// The job has done its work, and at that moment another program has the database for longer than Lyn waits: its lease is over when the
// database can be written again. It has run once all the same. And a job whose values nobody can read fails: it doesn't run without them.
{
  const away = app('jobs-away', {
    '.env': `APP_KEY=${KEY}\n`,
    'ui/pages/Index.lyncb': program('Index', none, '           RETURN ( <p>jobs</p> ).'),
    'ui/api.lyncb': [program('PRINTS', none, `           CALL "SYSTEM" USING "echo printed >> ran.txt; sleep 3"${back}`, '*> @Job("prints")\n'),
      program('READS', none, `           CALL "SYSTEM" USING "echo read >> ran.txt"${back}`, '*> @Job("reads")\n')].join('\n'),
  }, { database: 'database/app.sqlite' });
  const db = path.join(away, 'database/app.sqlite'), ran = path.join(away, 'ran.txt');
  const sql = q => run(['-batch', db, '.timeout 9000', q], { bin: 'sqlite3' }).then(r => r.out.trim());
  const put = (type, payload) => sql(`INSERT INTO lyn_jobs (type, payload, available_at, created_at, updated_at) VALUES ('${type}', '${payload}', 1, 1, 1)`);
  const s = await serve(away, PORT, { cwd: away });
  try {
    await put('prints', '[]');
    for (let i = 0; i < 100 && !fs.existsSync(ran); i++) await sleep(50);
    const holder = spawn('sqlite3', ['-batch', db], { stdio: ['pipe', 'ignore', 'ignore'] });
    holder.stdin.write(".timeout 9000\nBEGIN IMMEDIATE;\nUPDATE lyn_jobs SET lease_until = 1 WHERE status = 'running';\n");
    for (let i = 0; i < 300 && !/can't be told now/.test(s.log); i++) await sleep(50);
    check(/job 1 has ended, and the database can't be told now/.test(s.log), 'a job ends while the database is locked: the terminal says it', s.log);
    holder.stdin.end('COMMIT;\n');
    let row = '';
    for (let i = 0; i < 100 && !/completed/.test(row); i++) { await sleep(100); row = await sql('SELECT status, attempts FROM lyn_jobs'); }
    same([row, fs.readFileSync(ran, 'utf8')], ['completed|1', 'printed\n'], 'it is told later, and the job ran once');
    await put('reads', '{"cut": ');
    for (let i = 0; i < 100 && !/pending\|1/.test(row); i++) { await sleep(100); row = await sql("SELECT status, attempts, last_error FROM lyn_jobs WHERE type = 'reads'"); }
    same([row, fs.readFileSync(ran, 'utf8')], ["pending|1|The values of this job aren't JSON, so its program didn't run", 'printed\n'], 'a job whose values can\'t be read has failed, and its program didn\'t run');
  } finally { await s.stop(); }
}
done('Jobs and tasks');
