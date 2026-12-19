      *> LYN-API.cpy — Standard Lyn COBOL (.lyncb) Copybook Data Structures
       01  LYN-FRAMEWORK-INFO.
           05  LYN-NAME            PIC X(16) VALUE "lyn-cobol".
           05  LYN-EXT             PIC X(8)  VALUE ".lyncb".
           05  LYN-VERSION         PIC X(16) VALUE "0.1.2".

       01  LYN-HTTP-REQUEST.
           05  LYN-REQ-METHOD      PIC X(12).
           05  LYN-REQ-PATH        PIC X(256).
           05  LYN-REQ-QUERY       PIC X(512).
           05  LYN-REQ-ORIGIN      PIC X(256).
           05  LYN-REQ-HOST        PIC X(128).

       01  LYN-HTTP-RESPONSE.
           05  LYN-RES-STATUS      PIC 9(3)  VALUE 200.
           05  LYN-RES-CTYPE       PIC X(64) VALUE "text/html; charset=utf-8".
           05  LYN-RES-LOCATION    PIC X(256).

       01  LYN-LOAN-TERMS.
           05  LYN-PRINCIPAL       PIC S9(11)V99 COMP-3 VALUE 0.
           05  LYN-ANNUAL-RATE     PIC S9(5)V9999 COMP-3 VALUE 0.
           05  LYN-TERM-MONTHS     PIC 9(4) COMP-3 VALUE 12.
           05  LYN-FEE-PCT         PIC S9(5)V9999 COMP-3 VALUE 0.
           05  LYN-METHOD          PIC X(16) VALUE "diminishing".

       01  LYN-LOAN-RESULT.
           05  LYN-PROCESSING-FEE  PIC S9(11)V99 COMP-3 VALUE 0.
           05  LYN-NET-PROCEEDS    PIC S9(11)V99 COMP-3 VALUE 0.
           05  LYN-MONTHLY-PAY     PIC S9(11)V99 COMP-3 VALUE 0.
           05  LYN-TOTAL-INTEREST  PIC S9(11)V99 COMP-3 VALUE 0.
           05  LYN-TOTAL-PAYABLE   PIC S9(11)V99 COMP-3 VALUE 0.
