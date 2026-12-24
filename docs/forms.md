# Forms

## Fields

Give a field `IS STATE`, show it with `value`, and change it with `EVENT-VALUE`:

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. TeaOrder.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-NAME            PIC X(40)  VALUE SPACES IS STATE.
       01 WS-SIZE            PIC X(1)   VALUE "M" IS STATE.
       01 WS-COUNT           PIC 9(2)   VALUE 1 IS STATE.
       01 WS-GIFT            PIC 9(1)   VALUE 0 IS STATE.
       01 WS-NOTE            PIC X(200) VALUE SPACES IS STATE.
       01 WS-MESSAGE         PIC X(80)  VALUE SPACES IS STATE.

       PROCEDURE DIVISION.
           RETURN (
               <form onSubmit={PREVENT-DEFAULT;
                               CALL "placeTeaOrder" USING WS-NAME WS-COUNT GIVING WS-MESSAGE
                                   ON EXCEPTION MOVE EVENT-ERROR TO WS-MESSAGE
                               END-CALL}>
                   <input type="text" required value={WS-NAME} onInput={MOVE EVENT-VALUE TO WS-NAME} />
                   <input type="number" min="1" max="20" value={WS-COUNT} onInput={MOVE EVENT-VALUE TO WS-COUNT} />
                   <select value={WS-SIZE} onChange={MOVE EVENT-VALUE TO WS-SIZE}>
                       <option>S</option><option>M</option><option>L</option>
                   </select>
                   <label><input type="checkbox" checked={WS-GIFT = 1} onChange={TOGGLE WS-GIFT} /> A gift</label>
                   {WS-GIFT = 1 ? <textarea value={WS-NOTE} onInput={MOVE EVENT-VALUE TO WS-NOTE}></textarea> : null}
                   <button disabled={WS-NAME = ""}>Order {WS-COUNT}, size {WS-SIZE}</button>
                   <p role="status">{WS-MESSAGE}</p>
               </form>
           ).
       END PROGRAM TeaOrder.

*> @Public
*> @RateLimit(20, 60)
*> @Params(name: string, count: int)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. placeTeaOrder.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-NAME            PIC X(40)  VALUE SPACES.
       01 WS-COUNT           BINARY-LONG VALUE 0.
       01 WS-ANSWER          PIC X(80)  VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-STR" USING 1 WS-NAME
           CALL "LYN-RPC-ARG-INT" USING 2 WS-COUNT
           IF WS-NAME = SPACES OR WS-COUNT < 1 OR WS-COUNT > 20
               CALL "LYN-RPC-THROW" USING "A name, please, and 1 to 20 packs"
               GOBACK
           END-IF
           STRING "Thank you, " FUNCTION TRIM(WS-NAME) DELIMITED BY SIZE INTO WS-ANSWER
           CALL "LYN-RPC-RETURN-TEXT" USING WS-ANSWER
           GOBACK.
       END PROGRAM placeTeaOrder.
```

- `required`, `min` and `disabled` help the visitor. They guard nothing: the server function checks again.
- The picture is the longest value: `PIC X(40)` keeps 40 characters, `PIC 9(2)` keeps two digits.
- What somebody typed, ticked or chose in an `<input>` or `<textarea>` before the page's JavaScript ran stays. The state
  gets it from the first event of that field; until then a re-rendering shows the state again. A `<select>` shows the state
  from the start.

## What an event knows

| | |
|---|---|
| `EVENT-VALUE` | the text in the field |
| `EVENT-CHECKED` | 1 or 0 of a checkbox |
| `EVENT-KEY` | `"Enter"`, `"Escape"`, ... in `onKeyDown` |
| `EVENT-ERROR` | after `ON EXCEPTION`: what the server function said |

```jsx
<input type="checkbox" onChange={MOVE EVENT-CHECKED TO WS-GIFT} />
<input type="text" onKeyDown={IF EVENT-KEY = "Escape" MOVE SPACES TO WS-NAME END-IF} />
```

## A form without JavaScript

It posts to an endpoint, which sends the visitor on:

```cobol
*> ui/pages/Contact.lyncb
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Contact.

       PROCEDURE DIVISION.
           RETURN (
               <form method="post" action="/contact/send">
                   <input type="email" name="email" required />
                   <textarea name="text" required></textarea>
                   <button>Send</button>
               </form>
           ).
       END PROGRAM Contact.

*> @Endpoint(POST, "/contact/send")
*> @RateLimit(5, 300)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. CONTACT-SEND.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-EMAIL           PIC X(100) VALUE SPACES.
       01 WS-TEXT            PIC X(2000) VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-BODY-GET" USING "email" WS-EMAIL
           CALL "LYN-BODY-GET" USING "text" WS-TEXT
           IF WS-EMAIL = SPACES OR WS-TEXT = SPACES
               CALL "LYN-RES-TEXT" USING 422 "Fill in both fields"
               GOBACK
           END-IF
           CALL "LYN-PAGE-REDIRECT" USING "/about"
           GOBACK.
       END PROGRAM CONTACT-SEND.
```

Posts from another site are refused, so no token is needed in the form.

More rules at once: [Validation](validation.md).
