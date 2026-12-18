// Every way somebody would write @Auth, @Permission, @RateLimit … either counts or is an error: never a comment that
// looks like a guard and does nothing.   node tests/test_annotations.mjs
import { app, ask, check, done, program, run, same, serve } from './lib.mjs';

const PORT = Number(process.env.LYN_TEST_PORT || 4990);
const page = (name, above = '', { data = '', inside = '', after = '', markup = '' } = {}) =>
  `${program(name, `${data}       01 WS-N PIC 9(3) VALUE 1.`, `${inside}           RETURN ( <p>SECRET {WS-N}${markup}</p> ).`, above)}${after}`;

// ---- these count ----
const counts = {
  'above the program': '*> @Auth\n',
  'indented': '           *> @Auth\n',
  'without a space': '*>@Auth\n',
  'with a tab': '\t*>\t@Auth\n',
  'two arrows': '*>> @Auth\n',
  'stars': '*>*** @Auth\n',
  'with a role': '*> @Auth("admin")\n',
  'single quotes': "*> @Auth('admin')\n",
  'space before the bracket': '*> @Auth ("admin")\n',
  'two on one line': '*> @Auth @RateLimit(100, 60)\n',
  'two with a comma': '*> @Auth, @RateLimit(100, 60)\n',
  'empty lines after it': '*> @Auth\n\n\n',
  'other comments after it': '*> @Auth\n*> The page for members\n*>\n',
  'Windows line ends': '*> @Auth\r\n',
  'a byte order mark': '\uFEFF*> @Auth\n',
  'permission': '*> @Permission("pages.see")\n',
};

// ---- these are errors: the comment doesn't count there, or can't be read ----
const errors = {
  'lower case': { above: '*> @auth\n' },
  'upper case': { above: '*> @AUTH\n' },
  'misspelled': { above: '*> @Atuh\n' },
  'misspelled permission': { above: '*> @Permision("pages.see")\n' },
  'another framework\'s name': { above: '*> @Guard("admin")\n' },
  'a space after the @': { above: '*> @ Auth\n' },
  'open bracket': { above: '*> @Auth(\n' },
  'role without quotes': { above: '*> @Auth(admin)\n' },
  'text after it': { above: '*> @Auth only members\n' },
  'a full stop after it': { above: '*> @Auth.\n' },
  'text before it': { above: '*> Guard: @Auth\n' },
  'permission without a value': { above: '*> @Permission\n' },
  'empty permission': { above: '*> @Permission("")\n' },
  'rate limit with one number': { above: '*> @RateLimit(5)\n' },
  'rate limit of nothing': { above: '*> @RateLimit(0, 60)\n' },
  'over two lines': { above: '*> @Auth("admin",\n*>       "staff")\n' },
  'twice': { above: '*> @Auth("admin")\n*> @Auth\n' },
  'star in column 7': { above: '      * @Auth\n' },
  'star in column 1': { above: '* @Auth\n' },
  'slash in column 7': { above: '      / @Auth\n' },
  '// comment': { above: '// @Auth\n' },
  '# comment': { above: '# @Auth\n' },
  '/* comment */': { above: '/* @Auth */\n' },
  '/** comment over lines */': { above: '/**\n * @Auth\n */\n' },
  '-- comment': { above: '-- @Auth\n' },
  '<!-- comment -->': { above: '<!-- @Auth -->\n' },
  'no comment at all': { above: '@Auth\n' },
  '#[Auth]': { above: '#[Auth]\n' },
  'debug line': { above: '>>D @Auth\n' },
  'after code on the same line': { inside: '           MOVE 1 TO WS-N *> @Auth\n' },
  'in the procedure': { inside: '           *> @Auth\n' },
  'in the procedure, as */': { inside: '           /* @Auth */\n' },
  'in the data': { data: '       *> @Auth\n' },
  'after a field': { data: '       01 WS-B PIC X. *> @Auth\n' },
  'in the markup': { markup: '{/* @Auth */}' },
  'in the markup, as HTML': { markup: '<!-- @Auth -->' },
  'at the end of the file': { after: '*> @Auth\n' },
  'below the division': { division: '       *> @Auth\n' },
  'for something else': { above: '*> @Job("x")\n' },
  'unknown renderer': { above: '*> @Admin(renderer="tabel")\n' },
};

const name = i => `Case-${i}`;
const files = {};
files['src/Start.lyncb'] = program('START-UP', '       01 WS-N PIC 9.', '           CALL "LYN-PERM-DEFINE-ROLE" USING "staff" "Staff"\n           CALL "LYN-PERM-GRANT-ROLE" USING "staff" "pages.see"\n           GOBACK.', '*> @Init\n');
Object.values(counts).forEach((above, i) => { files[`src/pages/ok${i}.lyncb`] = page(name(i), above); });
const dir = app('annotations-ok', files);
const ok = await run(['check', dir]);
check(ok.code === 0, 'the annotations that count compile', ok.out);
if (ok.code === 0) {
  const s = await serve(dir, PORT);
  try {
    for (const [i, what] of Object.keys(counts).entries()) {
      const r = await ask(s, `/ok${i}`);
      check([302, 303, 401, 403].includes(r.status) && !r.text.includes('SECRET'), `counts: ${what}`, `${r.status} ${r.text.slice(0, 80)}`);
    }
  } finally { await s.stop(); }
}

const bad = {};
Object.values(errors).forEach((c, i) => { bad[`src/pages/bad${i}.lyncb`] = page(name(i), c.above || '', c).replace('IDENTIFICATION DIVISION.\n', m => m + (c.division || '')); });
const r = await run(['check', app('annotations-bad', bad)]);
check(r.code !== 0, 'check refuses them');
Object.keys(errors).forEach((what, i) => {
  const line = r.out.split('\n').find(l => l.includes(`/bad${i}.lyncb:`));
  check(!!line, `an error: ${what}`);
  if (process.env.SHOW) console.log(`  ${what.padEnd(34)} ${(line || '').replace(/^.*lyncb:/, '')}`);
});

// ---- functions and endpoints, and where an annotation has no meaning ----
const fn = (name, above, body = '           CALL "LYN-RPC-RETURN-TEXT" USING "x"\n           GOBACK.') => program(name, '       01 WS-N PIC 9.', body, above);
const single = async (what, text, want) => {
  const c = await run(['check', app('annotations-one', { 'src/pages/Index.lyncb': page('Index'), 'src/api/One.lyncb': text })]);
  check(want ? want.test(c.out) && c.code !== 0 : c.code === 0, what, c.out);
};
await single('@Server on a function is an error that says what to write', fn('load-it', '*> @Server\n'), /One\.lyncb:1: .*@Server.*@Public/s);
await single('@Public on a function counts', fn('load-it', '*> @Public\n'), null);
await single('an unknown @Scheduled time is an error', fn('load-it', '*> @Scheduled("61 * * * *")\n'), /One\.lyncb:\d+: @Scheduled/);
await single('a component annotation on a function is an error', fn('load-it', '*> @Route("/x")\n'), /One\.lyncb:1: @Route/);
await single('a guard above a FUNCTION-ID is an error: nothing would ask for it', `*> @Auth
       IDENTIFICATION DIVISION.
       FUNCTION-ID. DOUBLED.
       DATA DIVISION.
       LINKAGE SECTION.
       01 LK-N PIC 9(6).
       01 LK-R PIC 9(7).
       PROCEDURE DIVISION USING LK-N RETURNING LK-R.
           COMPUTE LK-R = LK-N * 2
           GOBACK.
       END FUNCTION DOUBLED.
`, /One\.lyncb:\d+: DOUBLED is a FUNCTION-ID.*without annotations/);
await single('an @ in prose and an e-mail address are fine', fn('load-it', '*> Ask anna@example.com, or @anna in the chat\n'), null);

same(Object.keys(errors).length > 35, true, 'all cases ran');
done('Annotations');
