// What the tests in this folder share: a server on a free port, requests, and a headless Chrome.
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

export const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
export const LYNCB = process.env.LYNCB || path.join(ROOT, 'bin/lyncb');
export const sleep = ms => new Promise(r => setTimeout(r, ms));

/** The first of n ports in a row that are free, on every address of this computer: another checkout, or anything else that runs
 *  here, may use any fixed one. LYN_TEST_PORT names the first one instead. */
export async function ports(n = 10) {
  if (process.env.LYN_TEST_PORT) return Number(process.env.LYN_TEST_PORT);
  const free = (port, host) => new Promise(r => { const l = net.createServer().once('error', () => r(false)).listen({ port, host, exclusive: true }, () => l.close(() => r(true))); });
  for (let i = 0; i < 200; i++) {
    const first = 20000 + Math.floor(Math.random() * 25000); // below the ones that systems hand out
    let all = true;
    for (let k = 0; k < n && all; k++) all = await free(first + k, '127.0.0.1') && await free(first + k, '0.0.0.0');
    if (all) return first;
  }
  throw new Error('no free ports');
}

/** Writes an app into build/tmp/<name>: { 'src/pages/Index.lyncb': '...' } */
export function app(name, files, config = {}) {
  const dir = path.join(ROOT, 'build/tmp', name);
  fs.rmSync(dir, { recursive: true, force: true });
  for (const [file, text] of Object.entries({ 'lyn.json': JSON.stringify({ name, database: 'data/app.sqlite', ...config }), ...files })) {
    fs.mkdirSync(path.dirname(path.join(dir, file)), { recursive: true });
    fs.writeFileSync(path.join(dir, file), text);
  }
  return dir;
}

export function run(args, options = {}) {
  return new Promise(done => {
    const p = spawn(options.bin || LYNCB, args, { cwd: options.cwd || ROOT, env: { ...process.env, ...options.env }, stdio: ['ignore', 'pipe', 'pipe'] });
    let out = '';
    running.add(p);
    const late = setTimeout(() => { out += '\n(stopped: it took too long)'; p.kill(); }, options.timeout || 180000);
    p.stdout.on('data', d => out += d);
    p.stderr.on('data', d => out += d);
    p.on('error', e => out += e.message);
    p.on('close', code => { clearTimeout(late); running.delete(p); done({ code, out }); });
  });
}

/** A program: fields, statements and markup in the order a .lyncb file has them */
export const program = (name, fields, body, above = '') => `${above}       IDENTIFICATION DIVISION.
       PROGRAM-ID. ${name}.
       DATA DIVISION.
       WORKING-STORAGE SECTION.
${fields}
       PROCEDURE DIVISION.
${body}
       END PROGRAM ${name}.
`;

// A test that stops half-way leaves no server and no Chrome on their ports for the next one
const running = new Set();
process.on('exit', () => running.forEach(p => p.kill()));
for (const sig of ['SIGINT', 'SIGTERM', 'SIGHUP']) process.on(sig, () => process.exit(1));

export async function serve(dir, port, options = {}) {
  const p = spawn(options.bin || LYNCB, ['serve', dir, '--port', String(port), ...(options.args || [])], { cwd: options.cwd || ROOT, env: { ...process.env, ...options.env } });
  running.add(p);
  const s = { port, base: `http://127.0.0.1:${port}`, log: '', process: p, ended: null };
  p.stdout.on('data', d => s.log += d);
  p.stderr.on('data', d => s.log += d);
  const closed = new Promise(r => p.on('close', code => { s.ended = code; running.delete(p); r(); }));
  s.stop = async () => { if (s.ended === null) p.kill('SIGTERM'); await closed; };
  const deadline = Date.now() + 180000; // the first start compiles the app
  while (Date.now() < deadline) {
    if (s.ended !== null) throw new Error(`the server of ${dir} ended with ${s.ended}:\n${s.log}`);
    // "Listening" too: the answer could come from another server on that port
    if (s.log.includes('Listening on')) try { await ask(s, '/_lyn/health'); return s; } catch { /* not yet */ }
    await sleep(50);
  }
  await s.stop();
  throw new Error(`the server of ${dir} doesn't answer:\n${s.log}`);
}

/** GitHub as a test says it: a program named curl, in front of the real one, gives the answers of tell({ url: [status, text] });
 *  every other URL is a 404, and status 0 is no answer. env is for the server */
export function hub(name) {
  const bin = path.join(ROOT, 'build/tmp', `${name}-bin`), answers = `${bin}.json`;
  const tell = world => fs.writeFileSync(answers, JSON.stringify(world));
  fs.mkdirSync(bin, { recursive: true });
  tell({});
  fs.writeFileSync(path.join(bin, 'curl'), `#!${process.execPath}
const url = process.argv[process.argv.length - 1], world = JSON.parse(require('fs').readFileSync(${JSON.stringify(answers)}));
const [status, text, ms = 0] = world[url] ?? [404, '{"message":"Not Found"}'];
if (status === 0) process.exit(7);
setTimeout(() => process.stdout.write(text + '\\n' + status), ms);
`, { mode: 0o755 });
  return { tell, env: { PATH: `${bin}:${process.env.PATH}` } };
}

/** A request with any header, also Host, which fetch() doesn't let through; from: the address of this computer that it comes from */
export function ask(s, url, { method = 'GET', headers = {}, body, from = '127.0.0.1', timeout = 30000 } = {}) {
  return new Promise((done, fail) => {
    if (body !== undefined && !Object.keys(headers).some(k => /^(content-length|transfer-encoding)$/i.test(k))) headers = { ...headers, 'Content-Length': Buffer.byteLength(body) };
    const r = http.request({ host: from, port: s.port, path: url, method, headers, agent: false, timeout }, res => {
      if (/event-stream/.test(res.headers['content-type'])) { done({ status: res.statusCode, headers: res.headers, text: '', cookie: '' }); r.destroy(); return; } // it wouldn't end
      const parts = [];
      res.on('data', d => parts.push(d));
      res.on('end', () => {
        const text = Buffer.concat(parts).toString();
        let json; try { json = JSON.parse(text); } catch { /* not JSON */ }
        done({ status: res.statusCode, headers: res.headers, text, json, cookie: (res.headers['set-cookie'] || []).map(c => c.split(';')[0]).join('; ') });
      });
    });
    r.on('error', fail);
    r.on('timeout', () => r.destroy(new Error(`no answer within ${timeout / 1000} s`)));
    r.end(body);
  });
}

export const rpc = (s, fn, args = [], cookie = '', headers = {}) => ask(s, '/_lyn/rpc', {
  method: 'POST', body: JSON.stringify({ fn, args }),
  headers: { 'Content-Type': 'application/json', 'X-Lyn-Rpc': '1', ...(cookie ? { Cookie: cookie } : {}), ...headers },
});

const CHROME = [process.env.CHROME, '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome', '/usr/bin/google-chrome', '/usr/bin/chromium', '/usr/bin/chromium-browser'].find(f => f && fs.existsSync(f));

/** A headless Chrome, or null when there is none on this computer */
export async function chrome(port) {
  if (!CHROME || process.env.LYN_NO_BROWSER) return null;
  const dir = fs.mkdtempSync(path.join(ROOT, 'build/tmp/chrome-'));
  const p = spawn(CHROME, ['--headless=new', `--remote-debugging-port=${port}`, `--user-data-dir=${dir}`, '--no-first-run', '--disable-gpu', '--disable-background-networking', '--disable-background-timer-throttling', '--disable-renderer-backgrounding', 'about:blank'], { stdio: 'ignore' });
  running.add(p);
  const sockets = [], closed = new Promise(r => p.on('close', () => { running.delete(p); r(); }));
  for (let i = 0; ; i++) {
    try { await fetch(`http://127.0.0.1:${port}/json/version`); break; } catch { if (i > 600) throw new Error('Chrome does not start'); await sleep(100); }
  }
  return {
    async page() {
      const t = await (await fetch(`http://127.0.0.1:${port}/json/new?about:blank`, { method: 'PUT' })).json();
      const ws = new WebSocket(t.webSocketDebuggerUrl);
      sockets.push(ws);
      await new Promise(r => ws.addEventListener('open', r));
      let id = 0;
      const waiting = new Map(), errors = [], loads = [];
      const send = (method, params = {}) => new Promise(r => { waiting.set(++id, r); ws.send(JSON.stringify({ id, method, params })); });
      ws.addEventListener('message', m => {
        const d = JSON.parse(m.data);
        if (d.id) { waiting.get(d.id)?.(d); waiting.delete(d.id); }
        else if (d.method === 'Runtime.exceptionThrown') errors.push(d.params.exceptionDetails.exception?.description || d.params.exceptionDetails.text);
        else if (d.method === 'Runtime.consoleAPICalled' && d.params.type === 'error') errors.push(d.params.args.map(a => a.value ?? a.description).join(' '));
        else if (d.method === 'Page.loadEventFired') loads.splice(0).forEach(r => r());
      });
      await send('Runtime.enable');
      await send('Page.enable');
      const js = async e => {
        const r = (await send('Runtime.evaluate', { expression: e, awaitPromise: true, returnByValue: true })).result;
        if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
        return r.result.value;
      };
      return {
        errors, js,
        async go(url) { const l = new Promise(r => loads.push(r)); await send('Page.navigate', { url }); await l; },
        /** Waits until the expression is true (while a page is being left or loaded, document.body may be null for a moment) */
        async until(e, what = e) {
          let last = '';
          for (let i = 0; i < 200; i++) {
            try { if (await js(e)) return; } catch (err) { last = ` (${err.message})`; }
            await sleep(25);
          }
          throw new Error(`never came true: ${what}${last}`);
        },
      };
    },
    async close() {
      sockets.forEach(ws => ws.close());
      p.kill();
      await closed;
      // Chrome's other processes end a little later and may still write
      for (let i = 0; i < 40; i++) { try { fs.rmSync(dir, { recursive: true, force: true }); return; } catch { await sleep(100); } }
    },
  };
}

let passed = 0;
const failures = [];
export function check(ok, what, detail = '') {
  if (ok) { passed++; return true; }
  failures.push(what);
  console.log(`  FAIL ${what}${detail === '' ? '' : `\n       ${typeof detail === 'string' ? detail : JSON.stringify(detail)}`}`);
  return false;
}
export const same = (got, want, what) => check(JSON.stringify(got) === JSON.stringify(want), what, `got  ${JSON.stringify(got)}\n       want ${JSON.stringify(want)}`);
export function done(title) {
  console.log(`${title}: ${passed} passed, ${failures.length} failed`);
  process.exitCode = failures.length ? 1 : 0;
}
