# State that components share

Two components that name the same `IS CONTEXT` have one value. A change in one shows in the other at once:

```cobol
*> src/components/Basket.lyncb
       IDENTIFICATION DIVISION.
       PROGRAM-ID. BasketButton.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-PACKS           PIC 9(4)   VALUE 0 IS CONTEXT "basket".

       PROCEDURE DIVISION.
           RETURN ( <button class="add" onClick={ADD 1 TO WS-PACKS}>Add to basket</button> ).
       END PROGRAM BasketButton.

       IDENTIFICATION DIVISION.
       PROGRAM-ID. BasketBadge.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-PACKS           PIC 9(4)   VALUE 0 IS CONTEXT "basket".

       PROCEDURE DIVISION.
           IF WS-PACKS = 0
               RETURN ( <span class="badge">Empty</span> )
           END-IF
           RETURN ( <span class="badge">{WS-PACKS} in the basket</span> ).
       END PROGRAM BasketBadge.

       IDENTIFICATION DIVISION.
       PROGRAM-ID. BasketPage.

       PROCEDURE DIVISION.
           RETURN ( <main><BasketBadge /><BasketButton /></main> ).
       END PROGRAM BasketPage.
```

Declare the field with the same picture and `VALUE` everywhere.

## A basket by product

With `VALUE "{}"` a context holds JSON, and a key can come from a field:

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. PackCounter.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-SKU             PIC X(20)  VALUE "mug".
       01 WS-PACKS           PIC X(1000) VALUE "{}" IS CONTEXT "packs".

       PROCEDURE DIVISION.
           CALL "LYN-PROP-GET" USING "sku" WS-SKU
           RETURN (
               <p>
                   {WS-PACKS[WS-SKU] ?? 0} packs
                   <button onClick={COMPUTE WS-PACKS[WS-SKU] = (WS-PACKS[WS-SKU] ?? 0) + 1}>+</button>
               </p>
           ).
       END PROGRAM PackCounter.
```

## How long it lasts

A context is in the open page. It stays when the visitor follows a link inside the app, and is gone after a reload.
For longer, keep it in the [session](auth.md#the-session) or the [database](database.md).
