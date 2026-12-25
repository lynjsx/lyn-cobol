// What stands behind a question of the server isn't sent to those it says no to, also when the same condition asks the state:
// IF WS-MAY = 1 AND WS-N < 2. Each form is one page; the page is opened by somebody who may and somebody who may not, its text
// and its scripts are searched for the value, and then its button is pressed a few times.   node tests/test_who_may_see.mjs
import fs from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';
import { app, check, done, ports, program, ROOT, run, same, serve } from './lib.mjs';

const PORT = await ports(4), PHONE = 'SECRET-PHONE';
const fields = `       01 WS-N               PIC 9(4)  VALUE 0 IS STATE.
       01 WS-PICK            PIC X(4)  VALUE "a" IS STATE.
       01 WS-WORD            PIC X(20) VALUE "-" IS STATE.
       01 WS-MAY             PIC 9     VALUE 0.
          88 MAY-SEE         VALUE 1.
       01 WS-TEXT            PIC X(4)  VALUE SPACES.
       01 WS-KIND            PIC X(4)  VALUE SPACES.
       01 WS-I               PIC 9(4)  VALUE 0.
       01 WS-PHONE           PIC X(20) VALUE SPACES.
       01 WS-SAID            PIC X(40) VALUE "-".`;
const START = `           CALL "LYN-PROP-GET" USING "may" WS-TEXT
           MOVE FUNCTION NUMVAL(WS-TEXT) TO WS-MAY
           CALL "LYN-PROP-GET" USING "kind" WS-KIND
           STRING "SECRET" "-PHONE" DELIMITED BY SIZE INTO WS-PHONE`;
const button = '<button onClick={ADD 1 TO WS-N}>{WS-N}</button>', END = `           RETURN ( <main>${button}<em>{WS-SAID}</em></main> ).`;
const say = 'MOVE WS-PHONE TO WS-SAID', when = c => `           IF ${c}\n               ${say}\n           END-IF`;

// name: [the statements, what is said for (may, n, kind), whether the page may have the value (without: when it is said for some n)]
const forms = {
  ServerFirst: [when('WS-MAY = 1 AND WS-N < 2'), (m, n) => m && n < 2 && PHONE],
  StateFirst: [when('WS-N < 2 AND WS-MAY = 1'), (m, n) => m && n < 2 && PHONE],
  NotYet: [when('WS-MAY = 1 AND WS-N > 1'), (m, n) => m && n > 1 && PHONE],
  OrElse: [`           IF WS-MAY = 0 OR WS-N > 1
               MOVE "no" TO WS-SAID
           ELSE
               ${say}
           END-IF`, (m, n) => m && n <= 1 ? PHONE : 'no'],
  NotOne: [when('NOT (WS-N > 1 OR NOT WS-MAY = 1)'), (m, n) => m && n <= 1 && PHONE],
  Brackets: [when('(WS-KIND = "a" OR WS-N > 1) AND (WS-MAY = 1 AND (WS-N < 3))'), (m, n, k) => m && (k === 'a' || n > 1) && n < 3 && PHONE],
  ShortForm: [when('WS-MAY = 1 AND WS-N < 2 AND WS-KIND = "a" OR "b"'), (m, n, k) => ((m && n < 2 && k === 'a') || k === 'b') && PHONE],
  Named: [when('MAY-SEE AND WS-N < 2'), (m, n) => m && n < 2 && PHONE],
  NotNamed: [`           IF NOT MAY-SEE OR WS-N IS GREATER THAN 1
               CONTINUE
           ELSE
               ${say}
           END-IF`, (m, n) => m && n <= 1 && PHONE],
  Words: [when('WS-MAY IS EQUAL TO 1 AND WS-N IS LESS THAN OR EQUAL TO 1 AND WS-KIND IS NOT EQUAL TO "x""y"'), (m, n) => m && n <= 1 && PHONE],
  Worked: [when('WS-MAY + 1 > 1 AND WS-N * 2 < 4 AND WS-MAY IS NUMERIC'), (m, n) => m && n < 2 && PHONE],
  EvaluateTrue: [`           EVALUATE TRUE
               WHEN WS-N > 2
                   MOVE "late" TO WS-SAID
               WHEN WS-MAY = 1 AND WS-N > 0
                   ${say}
               WHEN OTHER
                   MOVE "none" TO WS-SAID
           END-EVALUATE`, (m, n) => n > 2 ? 'late' : m && n > 0 ? PHONE : 'none'],
  EvaluateFalse: [`           EVALUATE FALSE
               WHEN WS-MAY = 0 OR WS-N > 1
                   ${say}
               WHEN OTHER
                   MOVE "none" TO WS-SAID
           END-EVALUATE`, (m, n) => m && n <= 1 ? PHONE : 'none'],
  EvaluateOther: [`           EVALUATE TRUE
               WHEN WS-MAY = 0
               WHEN WS-N > 1
                   MOVE "no" TO WS-SAID
               WHEN OTHER
                   ${say}
           END-EVALUATE`, (m, n) => m && n <= 1 ? PHONE : 'no'],
  EvaluateKind: [`           EVALUATE WS-KIND
               WHEN "a" THRU "b"
                   ${say}
               WHEN WS-PICK
                   MOVE "picked" TO WS-SAID
           END-EVALUATE`, (m, n, k) => (k === 'a' || k === 'b') && PHONE],
  EvaluateState: [`           EVALUATE WS-N
               WHEN 0 THRU 1
                   IF WS-MAY = 1
                       ${say}
                   END-IF
               WHEN OTHER
                   MOVE "late" TO WS-SAID
           END-EVALUATE`, (m, n) => n > 1 ? 'late' : m && PHONE],
  Inside: [`           IF WS-N > 0
               IF WS-N < 3 AND WS-MAY = 1
                   ${say}
               END-IF
           END-IF`, (m, n) => m && n > 0 && n < 3 && PHONE],
  ServerOutside: [`           IF WS-MAY = 1
               IF WS-N < 2
                   ${say}
               END-IF
           END-IF`, (m, n) => m && n < 2 && PHONE],
  ElseIf: [`           IF WS-N = 0
               MOVE "wait" TO WS-SAID
           ELSE IF WS-N < 3 AND WS-MAY = 1
               STRING "at " WS-PHONE DELIMITED BY SIZE INTO WS-SAID
           ELSE
               MOVE "no" TO WS-SAID
           END-IF
           END-IF`, (m, n) => n === 0 ? 'wait' : m && n < 3 ? `at ${PHONE}` : 'no'],
  AskedThen: [`           IF WS-MAY = 1 AND WS-N < 2
               ${say}
           END-IF
           MOVE 1 TO WS-MAY`, (m, n) => m && n < 2 && PHONE],
  Performed: [`           PERFORM SAY-IT`, (m, n) => m && n < 2 && PHONE, null, `${END}\n       SAY-IT.\n${when('WS-MAY = 1 AND WS-N < 2')}.`],
  Twice: [`           PERFORM SAY-IT\n           PERFORM SAY-IT`, (m, n) => m && n < 2 && PHONE, null, `${END}\n       SAY-IT.\n${when('WS-MAY = 1 AND WS-N < 2')}.`],
  Looped: [`           PERFORM VARYING WS-I FROM 1 BY 1 UNTIL WS-I > 2
               IF WS-MAY = 1 AND WS-N < 2
                   ${say}
               END-IF
           END-PERFORM`, (m, n) => m && n < 2 && PHONE],
  LoopedEvaluate: [`           PERFORM 2 TIMES
               MOVE "none" TO WS-SAID
               EVALUATE TRUE
                   WHEN WS-MAY = 0
                       MOVE "no" TO WS-SAID
                   WHEN WS-N < 2
                       ${say}
               END-EVALUATE
           END-PERFORM`, (m, n) => !m ? 'no' : n < 2 ? PHONE : 'none'],
  Titled: [`           IF WS-MAY = 1 AND WS-N < 2
               CALL "LYN-PAGE-TITLE" USING WS-PHONE
               MOVE "titled" TO WS-SAID
           END-IF`, (m, n) => m && n < 2 && 'titled', (m) => m === 1],
  Worked2: [`           IF WS-MAY = 1 AND WS-N < 2
               MOVE 1 TO WS-I
           END-IF
           IF WS-I = 1 AND WS-MAY = 1
               ${say}
           END-IF`, (m, n) => m && n < 2 && PHONE],
  // the end of the program behind it, and what comes after that
  Leaves: [`           IF WS-MAY = 0 OR WS-N > 1
               RETURN ( <main>${button}<em>no</em></main> )
           END-IF`, (m, n) => m && n <= 1 ? PHONE : 'no', null, `           RETURN ( <main>${button}<em>{WS-PHONE}</em></main> ).`],
  LeavesEarly: [`           IF WS-MAY = 0
               IF WS-N > 1
                   MOVE "many" TO WS-SAID
               END-IF
               RETURN ( <main>${button}<em>{WS-SAID}</em></main> )
           END-IF
           IF WS-N < 2
               ${say}
           END-IF`, (m, n) => m ? n < 2 && PHONE : n > 1 && 'many'],
  LeavesBoth: [`           IF WS-MAY = 0 OR WS-KIND = "b"
               RETURN ( <main>${button}<em>no</em></main> )
           ELSE
               IF WS-N > 1
                   RETURN ( <main>${button}<em>{WS-PHONE}</em></main> )
               END-IF
           END-IF`, (m, n, k) => !m || k === 'b' ? 'no' : n > 1 && PHONE],
  // a paragraph that events perform: the answers are right, whether the page was drawn with it or not
  EventDrawn: ['           PERFORM SAY-IT', (m, n) => m && n < 3 ? PHONE : 'no', m => m === 1, `           RETURN ( <main><button onClick={ADD 1 TO WS-N PERFORM SAY-IT}>{WS-N}</button><em>{WS-WORD}</em>{WS-MAY = 2 ? WS-PHONE : ""}</main> ).
       SAY-IT.
           IF WS-MAY = 1 AND WS-N < 3
               MOVE WS-PHONE TO WS-WORD
           ELSE
               MOVE "no" TO WS-WORD
           END-IF.`],
  EventAnd: ['', (m, n) => n > 0 && (m && n < 3 ? PHONE : 'no'), () => true, `           RETURN ( <main><button onClick={ADD 1 TO WS-N PERFORM SAY-IT 2 TIMES}>{WS-N}</button><em>{WS-WORD}</em>{WS-MAY = 2 ? WS-PHONE : ""}</main> ).
       SAY-IT.
           IF WS-MAY = 1 AND WS-N < 3
               MOVE WS-PHONE TO WS-WORD
           ELSE
               MOVE "no" TO WS-WORD
           END-IF.`],
  // in markup
  Markup: ['', (m, n) => m && n < 2 && PHONE, null, `           RETURN ( <main>${button}<em>{WS-N < 2 && WS-MAY = 1 ? WS-PHONE : "-"}</em></main> ).`],
  MarkupOr: ['', (m, n) => m && n < 2 && PHONE, null, `           RETURN ( <main>${button}<em>{!(WS-N < 2) || !MAY-SEE ? "-" : WS-PHONE}</em></main> ).`],
  MarkupPart: ['', (m, n) => m && n < 2 && PHONE, null, `           RETURN ( <main>${button}{WS-MAY = 1 && WS-N < 2 && <em title={WS-PHONE}>{WS-PHONE}</em>}{WS-MAY = 1 && WS-N < 2 ? null : <em>-</em>}</main> ).`],
};
const files = Object.fromEntries(Object.entries(forms).map(([name, [body, , , end]]) => [`ui/pages/${name}.lyncb`, program(name, fields, `${START}\n${body}${body && '\n'}${end || END}`)]));

const dir = app('who-may-see', files), s = await serve(dir, PORT);
const modules = path.join(ROOT, 'tests/pages/node_modules/jsdom');
if (!fs.existsSync(modules)) {
  if (process.env.CI) throw new Error('There is no jsdom: npm ci in tests/pages');
  console.log('  no jsdom here: what the pages show after a click is LEFT OUT');
}
const { JSDOM, VirtualConsole } = fs.existsSync(modules) ? createRequire(import.meta.url)(modules) : {};
try {
  for (const [name, [, says, has]] of Object.entries(forms)) for (const [may, kind] of [[1, 'a'], [0, 'a'], [1, 'b'], [0, 'b'], [0, 'c']]) {
    const url = `http://127.0.0.1:${s.port}/${name.toLowerCase()}?may=${may}&kind=${kind}`, who = `${name}, may = ${may}, kind = ${kind}`;
    const said = n => says(may, n, kind) || '-', page = await (await fetch(url)).text();
    let sent = page;
    for (const m of page.matchAll(/src="(\/[^"]+)"/g)) sent += await (await fetch(new URL(m[1], url))).text();
    const ever = has ? has(may) : [0, 1, 2, 3].some(n => said(n).includes(PHONE));
    if (!check(page.includes('<em'), `${who}: a page`, page.slice(0, 300))) continue;
    check(sent.includes('SECRET') === ever, `${who}: ${ever ? 'has the value' : 'nothing of the value is sent'}`, (sent.match(/.{0,80}SECRET.{0,80}/) || [''])[0]);
    if (!JSDOM) continue;
    const errors = [], quiet = new VirtualConsole();
    for (const type of ['jsdomError', 'error']) quiet.on(type, e => errors.push(String(e?.stack || e)));
    const w = new JSDOM(page, { url, runScripts: 'dangerously', resources: 'usable', pretendToBeVisual: true, virtualConsole: quiet, beforeParse(win) { win.matchMedia = () => ({ matches: false, addEventListener() {} }); win.scrollTo = () => {}; } }).window;
    if (w.document.readyState !== 'complete') await new Promise(r => w.addEventListener('load', r));
    const shown = [];
    for (let n = 0; n < 4; n++) {
      if (n) { w.document.querySelector('button').click(); await new Promise(r => setTimeout(r, 20)); }
      shown.push(w.document.querySelector('em').textContent.trim());
    }
    same([shown, errors], [[0, 1, 2, 3].map(said), []], `${who}: what it shows after 0, 1, 2 and 3 clicks`);
    w.close();
  }
} finally { await s.stop(); }

// Where the browser can't be given one answer
const refused = async (name, body, end, expected) => {
  const r = await run(['check', app('who-may-see-not', { 'ui/pages/Index.lyncb': program('Index', fields, `${START}\n${body}\n${end}`) })]);
  check(r.code === 1 && expected.test(r.out), name, r.out);
};
const asks = /only the server knows (a part of its condition|its condition)[^]*IF of its own/;
await refused('in a loop, with a field that the loop changes', `           PERFORM VARYING WS-I FROM 1 BY 1 UNTIL WS-I > 3
               IF WS-I = 2 AND WS-N < 2
                   ${say}
               END-IF
           END-PERFORM`, END, asks);
await refused('in a paragraph that is performed again after the field has changed', '           PERFORM SAY-IT\n           MOVE 1 TO WS-MAY\n           PERFORM SAY-IT', `${END}\n       SAY-IT.\n${when('WS-MAY = 1 AND WS-N < 2')}.`, asks);
await refused('in a paragraph that draws the page and that an event performs after it has changed the field', '           PERFORM SAY-IT', `           RETURN ( <main><button onClick={ADD 1 TO WS-N MOVE 1 TO WS-MAY PERFORM SAY-IT}>{WS-N}</button><em>{WS-WORD}</em></main> ).
       SAY-IT.
           IF WS-MAY = 1 AND WS-N < 3
               MOVE WS-PHONE TO WS-WORD
           ELSE
               MOVE "no" TO WS-WORD
           END-IF.`, /an event performs it again after it has changed what only the server knows/);
done('Who may see');
