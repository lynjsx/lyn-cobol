# Components, state and events

A program with `RETURN ( ... ).` is a component. In `src/pages` it is a page; elsewhere it is a tag.

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Tickets.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-QTY             PIC 9(4)   VALUE 2 IS STATE.
       01 WS-PRICE           PIC 9(4)   VALUE 25.
       01 WS-ANSWER          PIC X(80)  VALUE SPACES IS STATE.

       PROCEDURE DIVISION.
           RETURN (
               <section>
                   <button disabled={WS-QTY = 0} onClick={SUBTRACT 1 FROM WS-QTY}>-</button>
                   {" "}{WS-QTY}{" "}
                   <button onClick={ADD 1 TO WS-QTY}>+</button>
                   <p>Total: ${WS-QTY * WS-PRICE}</p>
                   <button onClick={CALL "orderTickets" USING WS-QTY GIVING WS-ANSWER}>Order</button>
                   <p>{WS-ANSWER}</p>
               </section>
           ).
       END PROGRAM Tickets.

*> @Public
*> @Params(quantity: int)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. orderTickets.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-QTY             BINARY-LONG VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-INT" USING 1 WS-QTY
           IF WS-QTY < 1 OR WS-QTY > 20
               CALL "LYN-RPC-THROW" USING "Order between 1 and 20 tickets"
           ELSE
               CALL "LYN-RPC-RETURN-TEXT" USING "Ordered"
           END-IF
           GOBACK.
       END PROGRAM orderTickets.
```

## Values from the tag, and children

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Panel.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-TITLE           PIC X(60)  VALUE "Untitled".
       01 WS-LEVEL           BINARY-LONG VALUE 1.

       PROCEDURE DIVISION.
           CALL "LYN-PROP-GET" USING "title" WS-TITLE
           CALL "LYN-PROP-INT" USING "level" WS-LEVEL
           RETURN (
               <section class={"panel level-" & WS-LEVEL}>
                   <h2>{WS-TITLE}</h2>
                   {children}
               </section>
           ).
       END PROGRAM Panel.

       IDENTIFICATION DIVISION.
       PROGRAM-ID. PanelPage.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-NAMES           PIC X(100) VALUE '["Ann","Bob"]' IS JSON.

       PROCEDURE DIVISION.
           RETURN (
               <>
                   <Panel title="People" level={2}>
                       <ul>{WS-NAMES.map((n, i) => (<li key={n}>{i + 1}. {n}</li>))}</ul>
                   </Panel>
                   <Panel><p>No title given</p></Panel>
               </>
           ).
       END PROGRAM PanelPage.
```

What the tag doesn't give leaves the field at its `VALUE`.

## Markup

```jsx
<>two elements <b>side by side</b></>
{WS-ROWS.length = 0 ? <p>None</p> : null}
<p class={WS-DONE = 1 ? "done" : "open"} style={"width:" & WS-PERCENT & "%"}>{WS-PERCENT}%</p>
<input disabled={WS-LOCKED = 1} />
one{" "}two
<article html={WS-TRUSTED-HTML} />
```

Text is escaped, and an address like `javascript:...` becomes `#`. `html={...}` writes HTML as it is: only for HTML that
you made, never for a visitor's text.

## Fields

| | |
|---|---|
| `IS STATE` | the browser may change it, and what depends on it follows. Or the component [works it out](#state-that-the-component-works-out) |
| `IS CONTEXT "cart"` | state shared by all components on the page |
| `IS LIVE "channel"` | follows events from the server (the browser asks every few seconds) |
| `IS JSON` | text that holds JSON: `WS-ROW.name`, `WS-ROWS.map((r) => (<li>{r.name}</li>))` |

Only fields that the browser code uses are sent to the browser. Every request starts with the `VALUE`s.
A page without state and events has no JavaScript in production.

## An IF on the state

`IF` and `EVALUATE` around a `RETURN` follow the state in the browser too. Paragraphs and a `FUNCTION-ID` in the same
file work on both sides:

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Counter.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-N               PIC 9(4)   VALUE 0 IS STATE.
       01 WS-NEXT            PIC 9(4)   VALUE 0.

       PROCEDURE DIVISION.
           PERFORM WHAT-IS-NEXT
           IF WS-N = 3
               RETURN ( <p>Three! <button onClick={MOVE 0 TO WS-N}>Again</button></p> )
           END-IF
           RETURN (
               <button onClick={PERFORM WHAT-IS-NEXT; MOVE WS-NEXT TO WS-N}>
                   {DOUBLED(WS-N)}, then {DOUBLED(WS-NEXT)}
               </button>
           ).
       WHAT-IS-NEXT.
           COMPUTE WS-NEXT = WS-N + 1.
       END PROGRAM Counter.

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
```

## State that the component works out

A field with `IS STATE` that the PROCEDURE DIVISION sets from other state works like a field without `IS STATE`:

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Level.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-COUNT           PIC 9(4)   VALUE 0 IS STATE.
       01 WS-LEVEL           PIC X(8)   VALUE "low" IS STATE.

       PROCEDURE DIVISION.
           IF WS-COUNT > 2
               MOVE "high" TO WS-LEVEL
           ELSE
               MOVE "low" TO WS-LEVEL
           END-IF
           RETURN ( <button onClick={ADD 1 TO WS-COUNT}>{WS-COUNT} {WS-LEVEL}</button> ).
       END PROGRAM Level.
```

`WS-LEVEL` follows `WS-COUNT`, on the server and in the browser. An event can't change it as well: the next change of
`WS-COUNT` would overwrite that. `lyncb check` says `state variable "WS-LEVEL" is computed in the component body and also
changed in an event handler`, with the line of the event. Let events change one field, and work out a second one from it.

A value that looks at no other state is the one that the state starts with: `MOVE 5 TO WS-N`, or a `CALL` that reads the
database. Events may change such a field. A field with `IS CONTEXT` or `IS LIVE` can start with a value too, but it can't
follow the state.

## Events

`onClick`, `onInput`, `onChange`, `onSubmit` and the others take COBOL statements; `;` may stand between them.
Besides the usual verbs: `TOGGLE WS-OPEN`, `MOVE EVENT-VALUE TO WS-NAME`, `PREVENT-DEFAULT`, `NAVIGATE "/path"`, `RELOAD`.
[What works in the browser](browser-code.md) has them all, and [Forms](forms.md) more about fields.

```jsx
<form onSubmit={PREVENT-DEFAULT;
                CALL "signIn" USING WS-EMAIL WS-PASSWORD
                    ON EXCEPTION MOVE EVENT-ERROR TO WS-ERROR
                    NOT ON EXCEPTION NAVIGATE "/"
                END-CALL}>
```

## Namespaces

`*> @Namespace("Shop.Components")` above the first program names the file; `*> @Use("Shop.Components.Tickets")` in
another file brings the tag `<Tickets />` there. `@Use("Shop.Components")` brings all of that namespace.

## Not possible

These are errors when compiling, with the line:

- changing a state field while drawing, after something was worked out from it
- working a state field out from other state, and changing it in an event too
- a component inside a part that the browser draws, or with changing values for a component that the server draws
- `FUNCTION LENGTH`, `MAX`, `MOD`, `INTEGER` and `REVERSE` inside markup: use `.length`, `Math.max`, `%`, or a paragraph
- `ON SIZE ERROR` in an event: check with `IF` first
- edited pictures (`PIC Z(8)9`) as state
- lower-case `onclick`, `srcdoc`, and `html={...}` together with children

`COPY` takes one line and no `REPLACING`.
