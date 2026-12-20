// What the server draws and what the browser draws must be the same HTML. The browser only touches what changed, so
// comparing after a click says nothing about the rest. Here the whole part goes away and comes back: two clicks on
// a toggle, and then every expression in it was worked out by the browser.
import { app, serve, chrome, check, same, done, program } from './lib.mjs';

const PORT = Number(process.env.LYN_TEST_PORT || 4990);

// [expression, in markup]. Fields: below.
const EXPRESSIONS = [
  'WS-TEXT', 'WS-EMPTY', 'WS-NUM', 'WS-DEC', 'WS-NEG', 'WS-LONG', 'WS-JSON.name', 'WS-JSON.missing', 'WS-JSON.deep.x',
  'WS-NUM + 1', 'WS-NUM * WS-DEC', 'WS-NUM / 3', '10 / 4', 'WS-NUM - 100', '0.1 + 0.2', '7 % 4', '-WS-NUM', '1 / 0',
  'WS-TEXT & "!"', 'WS-NUM & " x " & WS-DEC', '"a" & WS-EMPTY & "b"',
  'WS-NUM = 7 ? "yes" : "no"', 'WS-TEXT = "Tea & <b>cup</b>" ? "same" : "other"', 'WS-EMPTY = "" ? "empty" : "full"',
  'WS-NUM > 3 AND WS-DEC < 5 ? 1 : 2', 'WS-NUM = 1 OR WS-NUM = 7 ? 1 : 2', 'NOT WS-NUM = 7 ? 1 : 2', 'WS-NUM NOT = 7 ? 1 : 2', '!WS-NUM ? 1 : 2',
  'WS-NUM >= 7 && "and"', 'WS-EMPTY || "or"', 'WS-JSON.missing ?? "none"', 'WS-JSON.zero ?? "none"', 'WS-JSON.zero || "none"',
  'WS-JSON.t ? "t" : "f"', 'WS-JSON.f ? "t" : "f"', 'WS-JSON.nul ? "t" : "f"', 'WS-JSON.t', 'WS-JSON.f', 'WS-JSON.nul',
  'WS-LIST.length', 'WS-LIST.join("-")', 'WS-LIST[1]', 'WS-LIST[9]', 'WS-LIST.map((x) => x * 2).join(",")', 'WS-LIST.filter((x) => x > 2).length',
  'WS-LIST.reduce((a, b) => a + b, 0)', 'WS-LIST.includes(3) ? "in" : "out"', 'WS-LIST.slice(1, 2).join(",")', 'WS-LIST.reverse().join(",")',
  'WS-TEXT.length', 'WS-TEXT.toUpperCase()', 'WS-TEXT.toLowerCase()', 'WS-TEXT.slice(0, 3)', 'WS-TEXT.includes("cup") ? 1 : 0', 'WS-UTF.toUpperCase()', 'WS-UTF.length', 'WS-UTF.slice(0, 2)',
  'Fmt.money(WS-DEC, "$")', 'Fmt.money(1234567.5, "₱")', 'Fmt.money(-3, "$")', 'Fmt.fixed(WS-DEC, 1)', 'Fmt.fixed(2.005, 2)', 'Math.round(2.5)', 'Math.round(-2.5)', 'Math.floor(-2.5)', 'Math.ceil(2.1)', 'Math.max(1, WS-NUM)', 'Math.min(1, WS-NUM)', 'Math.abs(WS-NEG)',
  'Object.keys(WS-JSON).join(",")', 'Object.keys(WS-ORDER).join(",")', 'Object.values(WS-ORDER).join(",")', 'encodeURIComponent(WS-TEXT)', 'WS-ORDER["2"]',
  'FUNCTION UPPER-CASE(WS-TEXT)', 'FUNCTION LOWER-CASE(WS-TEXT)', 'FUNCTION TRIM(WS-TEXT)',
  'DOUBLED(WS-NUM)', 'SHOUT(WS-TEXT)', '1234567890123', '0.000001', '100000000 * 100000000', 'WS-BIG', 'WS-BIG + 1',
];
const MARKUP = [
  '<p>{WS-NUM}{" "}{WS-TEXT}</p>', '<p title={WS-TEXT} class={WS-NUM = 7 ? "on" : "off"}>x</p>', '<p hidden={WS-NUM = 7}>x</p>', '<p hidden={WS-NUM = 8}>x</p>',
  '<input value={WS-TEXT} disabled={WS-NUM > 100} required />', '<input type="checkbox" checked={WS-NUM = 7} />', '<a href={WS-URL}>bad</a>', '<a href={"/x?q=" & encodeURIComponent(WS-TEXT)}>ok</a>',
  '<ul>{WS-LIST.map((x, i) => (<li class={"n" & i}>{x}{i = 0 ? <b>first</b> : null}</li>))}</ul>', '<table><tbody>{WS-ROWS.map((r) => (<tr><td>{r.n}</td><td>{r.s}</td></tr>))}</tbody></table>',
  '<p>{WS-NUM = 7 && <u>seven</u>}</p>', '<p>{WS-NUM = 7 ? <b>a</b> : <i>b</i>}</p>', '<p>a{null}b{""}c</p>', '<p>&amp; &lt; &copy; “x”</p>', '<><b>1</b><i>2</i></>', '<p style={"width:" & WS-NUM & "px"}>w</p>',
  '<select value={WS-PICK}><option value="a">A</option><option value="b">B</option></select>', '<p data-n={WS-NUM} aria-hidden={WS-NUM = 7 ? "true" : "false"}>d</p>', '<textarea value={WS-TEXT}></textarea>',
];
const FIELDS = `       01 WS-SHOW            PIC 9(1)    VALUE 1 IS STATE.
       01 WS-TEXT            PIC X(40)   VALUE "Tea & <b>cup</b>" IS STATE.
       01 WS-UTF             PIC X(40)   VALUE "ñandú café" IS STATE.
       01 WS-EMPTY           PIC X(10)   VALUE SPACES IS STATE.
       01 WS-NUM             PIC 9(4)    VALUE 7 IS STATE.
       01 WS-DEC             PIC 9(4)V99 VALUE 2.50 IS STATE.
       01 WS-NEG             PIC S9(4)V9 VALUE -3.5 IS STATE.
       01 WS-LONG            BINARY-LONG VALUE -12 IS STATE.
       01 WS-BIG             PIC 9(15)   VALUE 123456789012345 IS STATE.
       01 WS-URL             PIC X(40)   VALUE "javascript:alert(1)" IS STATE.
       01 WS-PICK            PIC X(4)    VALUE "b" IS STATE.
       01 WS-LIST            PIC X(40)   VALUE "[3,1,2]" IS STATE IS JSON.
       01 WS-ROWS            PIC X(80)   VALUE "[{""n"":1,""s"":""<a>""},{""n"":2,""s"":null}]" IS STATE IS JSON.
       01 WS-JSON            PIC X(200)  VALUE "{""name"":""Ada"",""deep"":{""x"":4},""zero"":0,""t"":true,""f"":false,""nul"":null}" IS STATE IS JSON.
       01 WS-ORDER           PIC X(80)   VALUE "{""b"":1,""2"":5,""1"":3}" IS STATE IS JSON.`;
const HELPERS = `
       IDENTIFICATION DIVISION.
       FUNCTION-ID. DOUBLED.
       DATA DIVISION.
       LINKAGE SECTION.
       01 LK-N               PIC 9(6).
       01 LK-R               PIC 9(7).
       PROCEDURE DIVISION USING LK-N RETURNING LK-R.
           COMPUTE LK-R = LK-N * 2
           GOBACK.
       END FUNCTION DOUBLED.

       IDENTIFICATION DIVISION.
       FUNCTION-ID. SHOUT.
       DATA DIVISION.
       LINKAGE SECTION.
       01 LK-T               PIC X(40).
       01 LK-R               PIC X(42).
       PROCEDURE DIVISION USING LK-T RETURNING LK-R.
           MOVE SPACES TO LK-R
           STRING FUNCTION UPPER-CASE(FUNCTION TRIM(LK-T)) "!" DELIMITED BY SIZE INTO LK-R
           GOBACK.
       END FUNCTION SHOUT.
`;
// A top-level IF or EVALUATE on the state, in every form: the server draws it for ?n=0, 1, 2 and the browser gets
// there from n=0 with clicks. Each RETURN has a button with which WS-N goes on.
const NEXT = '<button onClick={IF WS-N = 2 MOVE 0 TO WS-N ELSE ADD 1 TO WS-N END-IF}>next</button>';
const VIEWS = {
  IfReturn: `IF WS-N = 1 RETURN (<div><b>one</b>${NEXT}</div>) END-IF\n           RETURN (<div><i>{WS-N}</i>${NEXT}</div>).`,
  IfPeriod: `IF WS-N = 1\n               RETURN (<div><b>one</b>${NEXT}</div>).\n           END-IF\n           RETURN (<div><i>{WS-N}</i>${NEXT}</div>).`,
  IfElse: `IF WS-N > 0 RETURN (<div><b>{WS-N}</b>${NEXT}</div>) ELSE RETURN (<p>none ${NEXT}</p>) END-IF.`,
  ElseIf: `IF WS-N = 0 RETURN (<div>zero${NEXT}</div>) ELSE IF WS-N = 1 RETURN (<p>one${NEXT}</p>) ELSE RETURN (<h3>two${NEXT}</h3>) END-IF END-IF.`,
  Evaluate: `EVALUATE WS-N WHEN 0 RETURN (<div>zero${NEXT}</div>) WHEN 1 RETURN (<p>one${NEXT}</p>) WHEN OTHER RETURN (<h3>more${NEXT}</h3>) END-EVALUATE.`,
  EvaluateTrue: `EVALUATE TRUE WHEN WS-N = 0 RETURN (<div>zero${NEXT}</div>) WHEN WS-N >= 1 RETURN (<p>{WS-N} up${NEXT}</p>) END-EVALUATE.`,
  Derived: `COMPUTE WS-D = WS-N * 10\n           IF WS-D > 5 MOVE "big" TO WS-T ELSE MOVE "small" TO WS-T END-IF\n           RETURN (<div>{WS-D} {WS-T}${NEXT}</div>).`,
  DerivedIf: `COMPUTE WS-D = WS-N * 10\n           IF WS-D > 5 RETURN (<div>{WS-D}${NEXT}</div>) END-IF\n           RETURN (<p>low ${NEXT}</p>).`,
  Paragraph: `PERFORM WORK-IT-OUT\n           RETURN (<div>{WS-T}${NEXT}</div>).\n       WORK-IT-OUT.\n           STRING "n is " WS-N DELIMITED BY SIZE INTO WS-T.`,
  Condition: `IF N-IS-ONE RETURN (<div>one${NEXT}</div>) END-IF\n           RETURN (<p>{N-IS-ONE ? "yes" : "no"}${NEXT}</p>).`,
  Fragment: `IF WS-N = 1 RETURN (<><b>one</b>${NEXT}</>) END-IF\n           RETURN (<><i>{WS-N}</i>${NEXT}</>).`,
  Nothing: `IF WS-N = 1 RETURN (<div>one${NEXT}</div>) END-IF\n           RETURN (<div>{WS-N = 2 ? <b>two</b> : null}${NEXT}</div>).`,
  Nested: `RETURN (<div>{WS-N = 0 ? <p>{WS-N = 0 ? <b>in</b> : <i>out</i>}</p> : <u>{"n" & WS-N}</u>}${NEXT}</div>).`,
  SharedParagraph: `PERFORM NEXT-ONE\n           RETURN (<div>{WS-N} then {WS-D}<button onClick={PERFORM NEXT-ONE; MOVE WS-D TO WS-N}>next</button></div>).\n       NEXT-ONE.\n           COMPUTE WS-D = WS-N + 1\n           IF WS-D > 2 MOVE 0 TO WS-D END-IF.`,
  EventParagraph: `RETURN (<div>{WS-N}<button onClick={PERFORM GO-ON}>next</button></div>).\n       GO-ON.\n           IF WS-N = 2 MOVE 0 TO WS-N ELSE ADD 1 TO WS-N END-IF.`,
};
// The same with IS STATE on the fields that the PROCEDURE DIVISION works out
const STATE_VIEWS = Object.fromEntries(['Derived', 'DerivedIf', 'Paragraph', 'SharedParagraph'].map(v => [`State${v}`, VIEWS[v]]));
Object.assign(STATE_VIEWS, {
  StateChain: `COMPUTE WS-D = WS-N * 10\n           MOVE WS-D TO WS-T\n           IF WS-T = "0010" MOVE "ten" TO WS-T END-IF\n           RETURN (<div>{WS-D} {WS-T}${NEXT}</div>).`,
  StateKeeps: `IF WS-N = 2 MOVE 7 TO WS-D END-IF\n           EVALUATE WS-N WHEN 1 MOVE "one" TO WS-T WHEN 2 STRING "n" WS-D DELIMITED BY SIZE INTO WS-T END-EVALUATE\n           RETURN (<div>{WS-D}[{WS-T}]${NEXT}</div>).`,
});
// Arithmetic: GnuCOBOL runs the statement on the server, cobol.js runs the same one after a click
const SUMS = [
  'ADD 9 TO A', 'ADD 95 TO A', 'SUBTRACT 9 FROM A', 'COMPUTE A = 7 / 2', 'COMPUTE A ROUNDED = 7 / 2', 'COMPUTE A = 1234', 'COMPUTE A = 0 - 3', 'MOVE 1234 TO A', 'MOVE 12.9 TO A', 'MOVE -5 TO A',
  'COMPUTE B = 10 / 3', 'COMPUTE B ROUNDED = 20 / 3', 'COMPUTE B = 0.1 + 0.2', 'COMPUTE B ROUNDED = 1.005', 'COMPUTE B = B * 1.1', 'MOVE 123456.789 TO B', 'COMPUTE B = 0 - 1.5', 'SUBTRACT 3.55 FROM B', 'MULTIPLY 3 BY B', 'DIVIDE 3 INTO B', 'DIVIDE B BY 4 GIVING B',
  'COMPUTE A = A / 0', 'COMPUTE A = 2 ** 5', 'COMPUTE A = (1 + 2) * 3 - 4',
  'MOVE "abcdefgh" TO T', 'MOVE "ab" TO T', 'MOVE A TO T', 'MOVE SPACES TO T', 'MOVE "7" TO A', 'IF T = "xy   " MOVE 1 TO A ELSE MOVE 2 TO A END-IF', 'IF A > 4 AND B < 3 MOVE 1 TO A END-IF', 'EVALUATE A WHEN 5 THRU 9 MOVE 1 TO A WHEN OTHER MOVE 2 TO A END-EVALUATE',
];
const sumFields = state => `       01 WS-A               PIC 9(2)    VALUE 8${state}.
       01 WS-B               PIC S9(5)V99 VALUE 2.50${state}.
       01 WS-T               PIC X(5)    VALUE "xy"${state}.`;
const sum = x => x.replace(/\b([ABT])\b/g, 'WS-$1');
const VIEW_FIELDS = `       01 WS-N               PIC 9(1)    VALUE 0 IS STATE.
          88 N-IS-ONE        VALUE 1.
       01 WS-I               BINARY-LONG VALUE 0.
       01 WS-D               PIC 9(4)    VALUE 0.
       01 WS-T               PIC X(20)   VALUE SPACES.`;

const ALL_VIEWS = { ...VIEWS, ...STATE_VIEWS };

const dir = app('same', {
  'src/pages/Index.lyncb': program('Index', FIELDS, `           RETURN (<main>
               <button id="toggle" onClick={TOGGLE WS-SHOW}>toggle</button>
               {WS-SHOW = 1 ? (<div id="all">
${EXPRESSIONS.map(e => `                   <p>{${e}}</p>`).join('\n')}
${MARKUP.map(m => `                   <section>${m}</section>`).join('\n')}
               </div>) : null}
           </main>).`) + HELPERS,
  'src/pages/Views.lyncb': program('Views', '       01 WS-X PIC X.', `           RETURN (<main>${Object.keys(ALL_VIEWS).map(v => `<section id="${v}"><V-${v} /></section>`).join('\n')}</main>).`),
  'src/pages/Sums.lyncb': program('Sums', '       01 WS-X PIC X.', `           RETURN (<main>${SUMS.map((_, i) => `<p><S-${i} /></p><p><C-${i} /></p>`).join('\n')}</main>).`),
  'src/Sums.lyncb': SUMS.map((x, i) => `${program(`S-${i}`, sumFields(''), `           ${sum(x)}\n           RETURN ( <b>{WS-A}|{WS-B}|{WS-T}</b> ).`)}\n${program(`C-${i}`, sumFields(' IS STATE'), `           RETURN ( <button onClick={${sum(x)}}>{WS-A}|{WS-B}|{WS-T}</button> ).`)}`).join('\n'),
  'src/Views.lyncb': Object.entries(ALL_VIEWS).map(([n, body]) => program(`V-${n}`, n in VIEWS ? VIEW_FIELDS : VIEW_FIELDS.replace(/(WS-[DT] .*)\./g, '$1 IS STATE.'), `           CALL "LYN-QUERY-INT" USING "n" WS-I
           MOVE WS-I TO WS-N
           ${body}`)).join('\n'),
});

// The markup without the marks by which the browser code finds its places
// (what is in a field the browser keeps as a property, so that counts and not the attribute)
const BARE = `(e => { const c = e.cloneNode(true); c.querySelectorAll('input').forEach(x => { if (x.type === 'checkbox') x.toggleAttribute('checked', x.checked); else { const v = x.value; x.removeAttribute('value'); x.setAttribute('value', v); } }); c.querySelectorAll('script').forEach(x => x.remove()); return c.innerHTML.replace(/<!--.*?-->/g, '').replace(/ data-pe[a-z-]*(="[^"]*")?/g, ''); })`;

let server, browser;
try {
  browser = await chrome(PORT + 5);
  server = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
  if (!browser) console.log('  no Chrome on this computer: only checked that the pages compile and are drawn');
  else {
    const page = await browser.page();
    await page.go(server.base + '/');
    const rows = `[...document.querySelectorAll('#all > *')].map(${BARE})`;
    const drawn = await page.js(rows);
    same(drawn.length, EXPRESSIONS.length + MARKUP.length, 'the server draws every row');
    await page.js(`document.querySelector('#toggle').click()`);
    await page.until(`!document.querySelector('#all')`, 'the part goes away');
    await page.js(`document.querySelector('#toggle').click()`);
    await page.until(`document.querySelector('#all')`, 'the part comes back');
    const again = await page.js(rows);
    [...EXPRESSIONS, ...MARKUP].forEach((e, i) => same(again[i], drawn[i], `browser and server agree on ${e}`));
    same(page.errors.splice(0), [], 'no errors in the browser');

    const seen = `Object.fromEntries([...document.querySelectorAll('main > section')].map(s => [s.id, ${BARE}(s)]))`;
    const byServer = [];
    for (const n of [0, 1, 2]) { await page.go(`${server.base}/views?n=${n}`); byServer.push(await page.js(seen)); }
    for (const v of Object.keys(ALL_VIEWS)) check(new Set(byServer.map(s => s[v])).size > 1, `${v} changes with the state`, byServer.map(s => s[v]));
    await page.go(`${server.base}/views?n=0`);
    for (const n of [1, 2, 0, 1]) { // the last two: back to a RETURN that was there before
      await page.js(`document.querySelectorAll('main > section').forEach(s => s.querySelector('button').click())`);
      await page.js('new Promise(r => setTimeout(r, 60))');
      const now = await page.js(seen);
      for (const v of Object.keys(ALL_VIEWS)) same(now[v], byServer[n][v], `${v} with ${n}`);
    }
    same(page.errors.splice(0), [], 'no errors in the browser');

    await page.go(`${server.base}/sums`);
    await page.js(`document.querySelectorAll('main button').forEach(b => b.click())`);
    await page.js('new Promise(r => setTimeout(r, 100))');
    const sums = await page.js(`[...document.querySelectorAll('main > p')].map(p => p.innerText)`);
    SUMS.forEach((x, i) => same(sums[2 * i + 1], sums[2 * i], `browser and GnuCOBOL agree on ${x}`));
    same(page.errors, [], 'no errors in the browser');
  }
  check(!/\[lyn\]|rror/.test(server.log), 'the server has nothing to say', server.log);
} finally {
  await server?.stop();
  await browser?.close();
}
done('Server and browser');
