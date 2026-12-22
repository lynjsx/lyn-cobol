// The documentation is true: programs in it compile, and every call, command and setting it names exists.
// node tests/test_docs.mjs
import fs from 'node:fs';
import path from 'node:path';
import { ROOT, app, check, done, run, same } from './lib.mjs';

const read = f => fs.readFileSync(path.join(ROOT, f), 'utf8');
const docs = ['README.md', 'SECURITY.md', 'llms.txt', ...fs.readdirSync(path.join(ROOT, 'docs')).map(f => `docs/${f}`)];
const source = fs.readdirSync(path.join(ROOT, 'src/c')).map(f => read(`src/c/${f}`)).join('\n');
const calls = new Set([...read('src/c/lyn_compiler.c').matchAll(/\{"(LYN-[A-Z0-9-]+)","[A-Za-z]*"\}/g)].map(m => m[1]));
const page = `       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       PROCEDURE DIVISION.\n           RETURN ( <p>x</p> ).\n       END PROGRAM Index.\n`;

let programs = 0;
const queue = [];
for (const f of docs) {
  const text = read(f);
  for (const [, code] of text.matchAll(/```cobol\n([^]*?)```/g)) {
    const n = programs++;
    queue.push(async () => {
      const r = await run(['check', app(`docs-${n % 4}-${n}`, { 'ui/pages/Index.lyncb': page, [code.match(/^\*> (ui\/\S+\.lyncb)\n/)?.[1] || (code.includes('@Route') ? 'ui/pages/Example.lyncb' : 'ui/Example.lyncb')]: code }, { database: 'database/app.sqlite' })]);
      check(r.code === 0, `${f}: program ${code.match(/PROGRAM-ID\. ([\w-]+)/)?.[1]} compiles`, r.out);
    });
  }
  const gone = f === 'docs/upgrading.md' ? ['LYN-QUEUE-COMPLETE'] : [];
  same([...new Set(text.match(/\bLYN-[A-Z0-9]+(?:-[A-Z0-9]+)+/g) || [])].filter(c => !calls.has(c) && !gone.includes(c)), [], `${f}: every call exists`);
  same([...new Set([...text.matchAll(/lyncb (new|[a-z]+:[a-z]+|serve|check|list|lsp|build|test|migrate)\b/g)].map(m => m[1]))].filter(c => !source.includes(`strcmp(cmd, "${c}")`)), [], `${f}: every command exists`);
  same([...new Set(text.match(/\b(?:LYN|APP|MAIL|SMTP|REDIS|CACHE|TRUSTED)_[A-Z0-9_]+/g) || [])].filter(c => !source.includes(`"${c}"`)), [], `${f}: every setting exists`);
  for (const [, to, at] of text.matchAll(/\]\(([^)#:]+)#([^)]+)\)/g)) check(read(path.join(path.dirname(f), to)).split('\n').some(l => /^#+ /.test(l) && l.replace(/^#+ /, '').toLowerCase().replace(/[^a-z0-9 -]/g, '').replaceAll(' ', '-') === at), `${f}: link to ${to}#${at}`);
  for (const [, to] of text.matchAll(/\]\(([^)#:]+)\)/g)) check(fs.existsSync(path.join(ROOT, path.dirname(f), to)), `${f}: link to ${to}`);
}
await Promise.all([1, 2, 3, 4].map(async () => { while (queue.length) await queue.shift()(); }));
check(programs >= 50, 'the programs were found', programs);
for (const f of ['llms.txt', 'docs/reference.md']) same([...calls].filter(c => !read(f).includes('`' + c + '`') && !(f === 'llms.txt' && read(f).includes(c))), [], `${f} has every call`);
const examples = docs.map(f => [...read(f).matchAll(/```(?:cobol|cobol kit|text)\n([^]*?)```/g)].map(m => m[1]).join('')).join('');
const low = ['LYN-COBOL-VERSION', 'LYN-HTML-ESCAPE-CHK', 'LYN-AMORT-CALC', 'LYN-PAYROLL-CALC', 'LYN-ROSTER-PAYROLL', 'LYN-CHECK-CRLF', 'LYN-CHECK-REDIRECT', 'LYN-CHECK-DOTFILE'];
same([...calls].filter(c => !low.includes(c) && !examples.includes(`"${c}"`)), [], 'every call has an example');
const linked = read('docs/README.md');
same(docs.filter(f => f.startsWith('docs/') && f !== 'docs/README.md' && !linked.includes(`](${f.slice(5)})`)), [], 'docs/README.md links to every guide');
done('Documentation');
