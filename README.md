# Lyn COBOL (`.lyncb`)

Write web pages in free-format COBOL with JSX in `RETURN ( ... ).`. GnuCOBOL compiles the programs to machine code
that runs on the server; the parts that react to clicks also become a little JavaScript.

**[Lyn COBOL on lynjsx.com](https://lynjsx.com/cobol)** · [Guides](https://lynjsx.com/cobol/docs) · [Live demos](https://lynjsx.com/cobol/demo)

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

This is an early release. Every change is tested on macOS and Ubuntu.

## Start

You need GnuCOBOL 3.1.2 or later, a C11 compiler and SQLite 3. `brew install gnucobol` on macOS; on Ubuntu
`apt-get install gnucobol3 libsqlite3-dev build-essential`.

```bash
make                              # bin/lyncb
./bin/lyncb new my-app
./bin/lyncb serve my-app          # http://127.0.0.1:8080
```

Source files end in `.lyncb` or `.lcob`; [both mean the same](docs/project-structure.md#file-extensions).

`lyncb check my-app` reports mistakes with file and line. `make test` runs all tests; it needs Node 22 or later, the
`sqlite3` command, `npm ci --ignore-scripts` in `tests/pages` once, and Chrome for the browser tests.

## Demos

| | Folder | Port in `lyn.json` |
|---|---|---|
| Tea shop | `examples/site` | 8081 |
| SprintFlow, a task board | `examples/kanban` | 8082 |
| ShiftGrid, staff shifts and payroll | `examples/roster` | 8083 |
| BayaniCoop, a cooperative's loans and savings | `examples/coop` | 8084 |

They have sign-in buttons for made-up people: don't put them on the internet as they are.

## More

[**All guides**](docs/README.md): [Getting started](docs/getting-started.md) ·
[Project structure](docs/project-structure.md) · [Pages](docs/pages.md) ·
[Components](docs/components.md) · [Forms](docs/forms.md) · [Server functions](docs/server-functions.md) ·
[Database](docs/database.md) · [Signing in](docs/auth.md) · [Jobs](docs/queue-and-schedule.md) ·
[Every call](docs/reference.md) · [Running it for visitors](docs/deploying.md) ·
[Changes for existing apps](docs/upgrading.md) · [llms.txt, for a language model](llms.txt)

MIT licence. To report a vulnerability, see [SECURITY.md](SECURITY.md).
