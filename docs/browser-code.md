# What works in the browser

Lyn turns events, and everything that follows the state, into JavaScript. `lyncb check` says so when something can't go
there.

## Statements in an event

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Workbench.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-N               PIC 9(3)   VALUE 1 IS STATE.
       01 WS-OPEN            PIC 9(1)   VALUE 0 IS STATE.
       01 WS-STEP            PIC X(1)   VALUE "a" IS STATE.
          88 STEP-DONE       VALUE "z".
       01 WS-LABEL           PIC X(40)  VALUE SPACES IS STATE.

       PROCEDURE DIVISION.
           RETURN (
               <div>
                   <button onClick={ADD 5 TO WS-N}>Add</button>
                   <button onClick={COMPUTE WS-N ROUNDED = WS-N * 1.5}>Grow</button>
                   <button onClick={IF WS-N > 100 MOVE 0 TO WS-N ELSE MULTIPLY 2 BY WS-N END-IF}>Double</button>
                   <button onClick={TOGGLE WS-OPEN}>Open</button>
                   <button onClick={SET STEP-DONE TO TRUE}>Finish</button>
                   <button onClick={STRING "Number " WS-N DELIMITED BY SIZE INTO WS-LABEL}>Label</button>
                   <button onClick={PERFORM START-OVER}>Start over</button>
                   <p>{WS-N} {WS-OPEN} {WS-STEP} {WS-LABEL}</p>
               </div>
           ).
       START-OVER.
           EVALUATE WS-STEP
               WHEN "z" MOVE "a" TO WS-STEP
               WHEN OTHER MOVE 1 TO WS-N
           END-EVALUATE.
       END PROGRAM Workbench.
```

| | |
|---|---|
| COBOL | `MOVE`, `ADD`, `SUBTRACT`, `MULTIPLY`, `DIVIDE`, `COMPUTE`, `IF`, `EVALUATE`, `STRING`, `SET ... TO TRUE`, `PERFORM` a paragraph |
| only in events | `TOGGLE`, `NAVIGATE`, `RELOAD`, `PREVENT-DEFAULT`, `CALL` of a server function |
| only on the server | `LYN-*` calls, files, `GO TO`, tables (`OCCURS`) |

Numbers behave as their picture says, also in the browser: `MOVE 123 TO` a `PIC 9(2)` gives 23, as in COBOL.

## Expressions in markup

```jsx
{WS-QTY * WS-PRICE}
{WS-FIRST & " " & WS-LAST}
{WS-QTY = 0 ? "none" : WS-QTY}
{WS-QTY > 3 AND WS-OPEN = 1 ? <b>many</b> : null}
{WS-ROW.address.city ?? "unknown"}
```

| on text | `.length` `.toUpperCase()` `.toLowerCase()` `.trim()` `.includes()` `.startsWith()` `.endsWith()` `.slice()` `.split()` |
|---|---|
| on lists | `.length` `.map()` `.filter()` `.find()` `.some()` `.every()` `.reduce()` `.sort()` `.reverse()` `.slice()` `.join()` `.includes()` |
| on numbers | `.toFixed()` |
| functions | `Fmt.money()` `Fmt.fixed()` `Math.round()` `Math.floor()` `Math.ceil()` `Math.max()` `Math.min()` `Math.abs()` `Object.keys()` `Object.values()` `encodeURIComponent()` |
| COBOL | `FUNCTION TRIM`, `FUNCTION UPPER-CASE`, `FUNCTION LOWER-CASE`, a `FUNCTION-ID` of this file |

`=` and `==` compare; `&` puts text together. With a minus sign, put spaces around it: `WS-A - WS-B`.

## What is sent

Only fields that browser code uses, and never a server function's code. A field that only the server needs stays there:

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. PriceTag.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-BOUGHT-FOR      PIC 9(5)   VALUE 70.
       01 WS-PRICE           PIC 9(5)   VALUE 0.
       01 WS-QTY             PIC 9(3)   VALUE 1 IS STATE.

       PROCEDURE DIVISION.
           COMPUTE WS-PRICE = WS-BOUGHT-FOR + 30
           RETURN ( <button onClick={ADD 1 TO WS-QTY}>{WS-QTY * WS-PRICE}</button> ).
       END PROGRAM PriceTag.
```

The page has `WS-QTY` and `WS-PRICE` in it; `WS-BOUGHT-FOR` isn't there.

What stands behind a condition that the server can decide isn't sent to those it says no to, also when the same condition asks the
state: `{WS-OPEN = "Y" && WS-MAY = 1 ? WS-PHONE : null}`, or `IF WS-MAY = 1 AND WS-OPEN = "Y"` with `MOVE WS-PHONE TO WS-SAID` in it.
The server answers `WS-MAY = 1` once, when it draws the page. Where that would have several answers, in a loop or a paragraph that
changes `WS-MAY`, it is an error: ask it once, in an `IF` around the `PERFORM`. It is also an error when an event changes `WS-MAY`
and then performs a paragraph that the page was drawn with.

What a visitor can read all the same: the values that an event uses, and the paragraphs that it performs, with their conditions; a
row that a list in an interactive part draws; and a value that is moved to a field first and covered later. So move it behind the
question.

A whole row in a field with `IS JSON` is sent whole when the browser uses it: select only columns that may be seen.
