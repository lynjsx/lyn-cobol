# Pages and addresses

A program with markup in `ui/pages` is a page.

| file | address |
|---|---|
| `ui/pages/Index.lyncb` | `/` |
| `ui/pages/About.lyncb` | `/about` |
| `ui/pages/products/Index.lyncb` | `/products` |
| any, with `*> @Route("/teas/{sku}")` | `/teas/mug`, `/teas/pot`, ... |

## A part of the address, and the query

`/teas/mug?tab=care`:

```cobol
*> ui/pages/TeaPage.lyncb
*> @Route("/teas/{sku}")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. TeaPage.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-SKU             PIC X(20)  VALUE SPACES.
       01 WS-TAB             PIC X(20)  VALUE "about".

       PROCEDURE DIVISION.
           CALL "LYN-PARAM-GET" USING "sku" WS-SKU
           CALL "LYN-QUERY-GET" USING "tab" WS-TAB
           CALL "LYN-PAGE-TITLE" USING WS-SKU
           RETURN (
               <main>
                   <h1>{WS-SKU}</h1>
                   <a href={"/teas/" & WS-SKU & "?tab=care"}>Care</a>
                   {WS-TAB = "care" ? <p>Wash by hand.</p> : <p>Good tea.</p>}
               </main>
           ).
       END PROGRAM TeaPage.
```

What isn't in the address leaves the field as it is, so `VALUE` is the default. For numbers:

```cobol
*> ui/pages/Archive.lyncb
*> @Route("/archive/{year}")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Archive.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-YEAR            BINARY-LONG VALUE 0.
       01 WS-PAGE            BINARY-LONG VALUE 1.
       01 WS-LIMIT-CENTS     BINARY-DOUBLE VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-PARAM-INT" USING "year" WS-YEAR
           CALL "LYN-QUERY-INT" USING "page" WS-PAGE
*> ?max=12.50 gives 1250
           CALL "LYN-QUERY-DEC" USING "max" WS-LIMIT-CENTS
           IF WS-YEAR < 1959
               CALL "LYN-PAGE-NOT-FOUND"
           END-IF
           RETURN ( <h1>{WS-YEAR}, page {WS-PAGE}, up to {WS-LIMIT-CENTS} cents</h1> ).
       END PROGRAM Archive.
```

`LYN-PAGE-NOT-FOUND` answers 404 with your `NotFound` page.

## Around every page

```cobol
*> ui/pages/Layout.lyncb
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Layout.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-PATH            PIC X(100) VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-PAGE-PATH" USING WS-PATH
           CALL "LYN-PAGE-STYLESHEET" USING "/style.css"
           CALL "LYN-PAGE-HEAD" USING '<link rel="icon" href="/icon.svg" />'
           RETURN (
               <div>
                   <nav>
                       <a href="/" aria-current={WS-PATH = "/" ? "page" : null}>Home</a>
                       <a href="/about" aria-current={WS-PATH = "/about" ? "page" : null}>About</a>
                   </nav>
                   {children}
               </div>
           ).
       END PROGRAM Layout.
```

`LYN-PAGE-HEAD` writes its HTML as it is: never give it text from a visitor.

A page without the layout:

```cobol
*> ui/pages/Receipt.lyncb
*> @NoLayout
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Receipt.

       PROCEDURE DIVISION.
           RETURN ( <main class="print"><h1>Receipt</h1></main> ).
       END PROGRAM Receipt.
```

## Not found

```cobol
*> ui/pages/NotFound.lyncb
       IDENTIFICATION DIVISION.
       PROGRAM-ID. NotFound.

       PROCEDURE DIVISION.
           CALL "LYN-PAGE-TITLE" USING "Not found"
           RETURN ( <p>Nothing here. <a href="/">Home</a></p> ).
       END PROGRAM NotFound.
```

## Going somewhere else

```cobol
*> ui/pages/Old.lyncb
*> @Route("/old-address")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. OldAddress.

       PROCEDURE DIVISION.
           CALL "LYN-PAGE-REDIRECT" USING "/about"
           RETURN ( <p>Moved</p> ).
       END PROGRAM OldAddress.
```

Only addresses of this app work. An address of another site is ignored, so `?next=https://...` can't send visitors away.

In the browser: `<a href="/about">`, or `onClick={NAVIGATE "/about"}`.

## For some visitors only

```cobol
*> ui/pages/Accounts.lyncb
*> @Auth("admin")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Accounts.

       PROCEDURE DIVISION.
           RETURN ( <h1>Accounts</h1> ).
       END PROGRAM Accounts.
```

Somebody who isn't signed in goes to `/login` when the app has that page, and gets 401 otherwise. A wrong role gets 403.
See [Signing in and permissions](auth.md).
