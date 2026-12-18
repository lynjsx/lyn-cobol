>>SOURCE FORMAT FREE
*> lyn-security.cob — GnuCOBOL Security Baseline Validators (H-08, H-09, H-10)

IDENTIFICATION DIVISION.
PROGRAM-ID. LYN-CHECK-CRLF.
*> Returns 1 if header/URL contains CR (0x0D), LF (0x0A), or NUL (0x00) (H-08).
DATA DIVISION.
WORKING-STORAGE SECTION.
01  WS-I                PIC 9(5) COMP VALUE 1.
01  WS-CH               PIC X(1).
LINKAGE SECTION.
01  LK-STR              PIC X(1024).
01  LK-LEN              BINARY-LONG.
01  LK-HAS-CTL          BINARY-LONG.
PROCEDURE DIVISION USING BY REFERENCE LK-STR BY REFERENCE LK-LEN BY REFERENCE LK-HAS-CTL.
    MOVE 0 TO LK-HAS-CTL
    PERFORM VARYING WS-I FROM 1 BY 1 UNTIL WS-I > LK-LEN OR WS-I > 1024
        MOVE LK-STR(WS-I:1) TO WS-CH
        IF WS-CH = X"0D" OR WS-CH = X"0A" OR WS-CH = X"00" THEN
            MOVE 1 TO LK-HAS-CTL
            EXIT PERFORM
        END-IF
    END-PERFORM
    GOBACK.
END PROGRAM LYN-CHECK-CRLF.

IDENTIFICATION DIVISION.
PROGRAM-ID. LYN-CHECK-REDIRECT.
*> Validates local-only redirect (H-09): must start with '/' and not '//' or '/\', and hold no
*> control character (a browser drops a tab or newline inside a URL).
DATA DIVISION.
WORKING-STORAGE SECTION.
01  WS-I                PIC 9(5) COMP VALUE 1.
LINKAGE SECTION.
01  LK-URL              PIC X(512).
01  LK-LEN              BINARY-LONG.
01  LK-ALLOW-EXT        BINARY-LONG.
01  LK-IS-SAFE          BINARY-LONG.
PROCEDURE DIVISION USING BY REFERENCE LK-URL BY REFERENCE LK-LEN BY REFERENCE LK-ALLOW-EXT BY REFERENCE LK-IS-SAFE.
    MOVE 0 TO LK-IS-SAFE
    IF LK-LEN < 1 THEN
        GOBACK
    END-IF
    PERFORM VARYING WS-I FROM 1 BY 1 UNTIL WS-I > LK-LEN OR WS-I > 512
        IF LK-URL(WS-I:1) < SPACE OR LK-URL(WS-I:1) = X"7F" THEN
            GOBACK
        END-IF
    END-PERFORM
    IF LK-URL(1:1) = "/" THEN
        IF LK-LEN >= 2 AND (LK-URL(2:1) = "/" OR LK-URL(2:1) = "\") THEN
            MOVE 0 TO LK-IS-SAFE
        ELSE
            MOVE 1 TO LK-IS-SAFE
        END-IF
    ELSE
        IF LK-ALLOW-EXT = 1 THEN
            IF (LK-LEN > 7 AND FUNCTION LOWER-CASE(LK-URL(1:7)) = "http://")
               OR (LK-LEN > 8 AND FUNCTION LOWER-CASE(LK-URL(1:8)) = "https://") THEN
                MOVE 1 TO LK-IS-SAFE
            END-IF
        END-IF
    END-IF
    GOBACK.
END PROGRAM LYN-CHECK-REDIRECT.

IDENTIFICATION DIVISION.
PROGRAM-ID. LYN-CHECK-DOTFILE.
*> Blocks hidden dotfiles in static paths except /.well-known/ (H-10).
DATA DIVISION.
WORKING-STORAGE SECTION.
01  WS-I                PIC 9(5) COMP VALUE 1.
01  WS-AT-SEG           PIC 9(1) VALUE 1.
LINKAGE SECTION.
01  LK-PATH             PIC X(512).
01  LK-LEN              BINARY-LONG.
01  LK-IS-BLOCKED       BINARY-LONG.
PROCEDURE DIVISION USING BY REFERENCE LK-PATH BY REFERENCE LK-LEN BY REFERENCE LK-IS-BLOCKED.
    MOVE 0 TO LK-IS-BLOCKED
    MOVE 1 TO WS-AT-SEG
    PERFORM VARYING WS-I FROM 1 BY 1 UNTIL WS-I > LK-LEN OR WS-I > 512
        IF LK-PATH(WS-I:1) = "/" OR LK-PATH(WS-I:1) = "\" THEN
            MOVE 1 TO WS-AT-SEG
        ELSE
            IF WS-AT-SEG = 1 THEN
                IF LK-PATH(WS-I:1) = "." THEN
                    IF WS-I + 10 <= LK-LEN AND LK-PATH(WS-I:11) = ".well-known"
                       AND (WS-I + 11 > LK-LEN OR LK-PATH(WS-I + 11:1) = "/") THEN
                        CONTINUE
                    ELSE
                        MOVE 1 TO LK-IS-BLOCKED
                        EXIT PERFORM
                    END-IF
                END-IF
                MOVE 0 TO WS-AT-SEG
            END-IF
        END-IF
    END-PERFORM
    GOBACK.
END PROGRAM LYN-CHECK-DOTFILE.
