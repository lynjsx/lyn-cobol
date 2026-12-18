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
for (const f of docs) {
  const text = read(f);
  for (const [, code] of text.matchAll(/```cobol\n([^]*?)```/g)) {
    programs++;
    const r = await run(['check', app('docs', { 'src/pages/Index.lyncb': page, [code.includes('@Route') ? 'src/pages/Example.lyncb' : 'src/Example.lyncb']: code })]);
    check(r.code === 0, `${f}: program ${code.match(/PROGRAM-ID\. ([\w-]+)/)?.[1]} compiles`, r.out);
  }
  const gone = f === 'docs/upgrading.md' ? ['LYN-QUEUE-COMPLETE'] : [];
  same([...new Set(text.match(/\bLYN-[A-Z0-9]+(?:-[A-Z0-9]+)+/g) || [])].filter(c => !calls.has(c) && !gone.includes(c)), [], `${f}: every call exists`);
  same([...new Set([...text.matchAll(/lyncb (new|[a-z]+:[a-z]+|serve|check|list|lsp|build|test|migrate)\b/g)].map(m => m[1]))].filter(c => !source.includes(`strcmp(cmd, "${c}")`)), [], `${f}: every command exists`);
  same([...new Set(text.match(/\b(?:LYN|APP|MAIL|SMTP|REDIS|CACHE|TRUSTED)_[A-Z0-9_]+/g) || [])].filter(c => !source.includes(`"${c}"`)), [], `${f}: every setting exists`);
  for (const [, to] of text.matchAll(/\]\(([^)#:]+)\)/g)) check(fs.existsSync(path.join(ROOT, path.dirname(f), to)), `${f}: link to ${to}`);
}
check(programs >= 9, 'the programs were found', programs);
same([...calls].filter(c => !read('llms.txt').includes(c)), [], 'llms.txt has every call');
done('Documentation');
