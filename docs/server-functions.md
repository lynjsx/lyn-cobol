# Server functions

A program without markup and with a guard above it can be called from an event. Here the two stand in one file:

```cobol
*> src/components/LoanCheck.lyncb
       IDENTIFICATION DIVISION.
       PROGRAM-ID. LoanCheck.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-LOAN            PIC 9(6)   VALUE 1000 IS STATE.
       01 WS-ANSWER          PIC X(64)  VALUE SPACES IS STATE.

       PROCEDURE DIVISION.
           IF WS-ANSWER NOT = SPACES
               RETURN (
                   <p>
                       <strong>{WS-ANSWER}</strong>
                       <button onClick={MOVE SPACES TO WS-ANSWER}>Change</button>
                   </p>
               )
           END-IF
           RETURN (
               <p>
                   {WS-LOAN} to borrow
                   <button onClick={ADD 1000 TO WS-LOAN}>More</button>
                   <button onClick={CALL "checkLoan" USING WS-LOAN GIVING WS-ANSWER}>Ask</button>
               </p>
           ).
       END PROGRAM LoanCheck.

*> @Public
*> @Params(amount: int)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. checkLoan.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-LOAN            BINARY-LONG VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-INT" USING 1 WS-LOAN
           IF WS-LOAN >= 5000
               CALL "LYN-RPC-RETURN-TEXT" USING "This loan needs a co-maker"
           ELSE
               CALL "LYN-RPC-RETURN-TEXT" USING "No co-maker needed"
           END-IF
           GOBACK.
       END PROGRAM checkLoan.
```

1. A click on **Ask** sends `WS-LOAN` to the server. The browser never gets the code of `checkLoan`.
2. `LYN-RPC-ARG-INT` reads value 1, `LYN-RPC-RETURN-TEXT` answers.
3. `GIVING` puts the answer into `WS-ANSWER`. That is state, so the `IF` now draws the other `RETURN`.

## Who may call it

One of these above the program, or `check` refuses it:

```text
*> @Public                        everybody
*> @Auth                          who is signed in
*> @Auth("admin", "staff")        with one of these roles
*> @Permission("loans.approve")   with this permission
*> @RateLimit(10, 60)             also: 10 times in 60 seconds from one address
```

A function that no event calls can't be called from outside either, whatever stands above it.

## Values

`@Params` names the values in their order. A value of another type is refused before your program runs.

| `@Params` | read it with | into |
|---|---|---|
| `int` | `LYN-RPC-ARG-INT` | `BINARY-LONG` |
| `float` | `LYN-RPC-ARG-DEC` | `BINARY-DOUBLE`, in hundredths: 12.5 gives 1250 |
| `string` | `LYN-RPC-ARG-STR` | `PIC X(n)` |
| `bool` | `LYN-RPC-ARG-STR` | `PIC X(5)`: `true` or `false` |
| `array`, `object` | `LYN-RPC-ARG-STR` | `PIC X(n)` with JSON |

## Answers

| | |
|---|---|
| `LYN-RPC-RETURN-TEXT` | text, as it is |
| `LYN-RPC-RETURN-JSON` | JSON, for a field with `IS STATE IS JSON` |
| `LYN-RPC-THROW` | an error: the browser goes to `ON EXCEPTION` |

A list that the browser loads:

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. TeaSearch.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-WORD            PIC X(40)  VALUE SPACES IS STATE.
       01 WS-FOUND           PIC X(4000) VALUE "[]" IS STATE IS JSON.
       01 WS-ERROR           PIC X(100) VALUE SPACES IS STATE.

       PROCEDURE DIVISION.
           RETURN (
               <section>
                   <input type="search" value={WS-WORD} onInput={MOVE EVENT-VALUE TO WS-WORD} />
                   <button onClick={MOVE SPACES TO WS-ERROR;
                                    CALL "searchTeas" USING WS-WORD GIVING WS-FOUND
                                        ON EXCEPTION MOVE EVENT-ERROR TO WS-ERROR
                                    END-CALL}>Search</button>
                   {WS-ERROR != "" ? <p role="alert">{WS-ERROR}</p> : null}
                   <ul>{WS-FOUND.map((t) => (<li key={t.sku}>{t.name}</li>))}</ul>
               </section>
           ).
       END PROGRAM TeaSearch.

*> @Public
*> @RateLimit(60, 60)
*> @Params(word: string)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. searchTeas.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-WORD            PIC X(40)  VALUE SPACES.
       01 WS-ARGS            PIC X(100) VALUE "[]".
       01 WS-ROWS            PIC X(4000) VALUE "[]".

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-STR" USING 1 WS-WORD
           IF WS-WORD = SPACES
               CALL "LYN-RPC-THROW" USING "Type a word first"
               GOBACK
           END-IF
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-WORD
           CALL "LYN-DB-QUERY" USING
               "SELECT sku, name FROM teas WHERE name LIKE '%' || ? || '%' ORDER BY name LIMIT 20"
               WS-ARGS WS-ROWS
           CALL "LYN-RPC-RETURN-JSON" USING WS-ROWS
           GOBACK.
       END PROGRAM searchTeas.
```

`LYN-RPC-THROW` doesn't end the program: write `GOBACK` after it.

## While it runs

Show something before the `CALL`; the answer replaces it:

```jsx
<button onClick={MOVE "Asking..." TO WS-ANSWER;
                 CALL "checkLoan" USING WS-LOAN GIVING WS-ANSWER
                     ON EXCEPTION MOVE "That didn't work" TO WS-ANSWER
                     NOT ON EXCEPTION ADD 1 TO WS-ASKED
                 END-CALL}>Ask</button>
```

## Is it theirs?

A guard says who may call, not which row they may touch. Put the owner into the `WHERE`:

```cobol
*> @Auth
*> @Params(id: int)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. removeMyNote.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-NOTE-ID         PIC X(20)  VALUE SPACES.
       01 WS-ME              PIC X(400) VALUE SPACES.
       01 WS-MY-ID           PIC X(20)  VALUE SPACES.
       01 WS-SIGNED-IN       BINARY-LONG VALUE 0.
       01 WS-ARGS            PIC X(100) VALUE "[]".

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-STR" USING 1 WS-NOTE-ID
           CALL "LYN-AUTH-USER" USING WS-ME WS-SIGNED-IN
           CALL "LYN-JSON-FIELD" USING WS-ME "id" WS-MY-ID
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-NOTE-ID
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-MY-ID
           CALL "LYN-DB-EXEC" USING "DELETE FROM notes WHERE id = ? AND owner_id = ?" WS-ARGS
           CALL "LYN-RPC-RETURN-TEXT" USING "Removed"
           GOBACK.
       END PROGRAM removeMyNote.
```

## Another name for the browser

`@Rpc` gives a program the name that `CALL` uses. This one also takes an amount with decimals:

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. TipJar.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-AMOUNT          PIC 9(4)V99 VALUE 2.50 IS STATE.
       01 WS-THANKS          PIC X(60)  VALUE SPACES IS STATE.

       PROCEDURE DIVISION.
           RETURN (
               <p>
                   <button onClick={CALL "give-tip" USING WS-AMOUNT GIVING WS-THANKS}>Give {WS-AMOUNT}</button>
                   {WS-THANKS}
               </p>
           ).
       END PROGRAM TipJar.

*> @Rpc(give-tip)
*> @Public
*> @Params(amount: float)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. TIP-HANDLER.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-CENTS           BINARY-DOUBLE VALUE 0.
       01 WS-MONEY           PIC X(32)  VALUE SPACES.
       01 WS-ANSWER          PIC X(60)  VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-DEC" USING 1 WS-CENTS
           CALL "LYN-FMT-MONEY" USING WS-CENTS WS-MONEY
           STRING "Thank you for $" FUNCTION TRIM(WS-MONEY) DELIMITED BY SIZE INTO WS-ANSWER
           CALL "LYN-RPC-RETURN-TEXT" USING WS-ANSWER
           GOBACK.
       END PROGRAM TIP-HANDLER.
```

## From outside

The browser sends `POST /_lyn/rpc` with `Content-Type: application/json` and `X-Lyn-Rpc: 1`:

```json
{ "fn": "checkLoan", "args": [6000] }
```

For other programs, write an [endpoint](endpoints.md): that has an address of its own.
