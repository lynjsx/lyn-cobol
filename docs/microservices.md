# Splitting an app

Mark what other services would need:

```cobol
*> @Service
*> @Auth
*> @Params(sku: string)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. stockOf.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-SKU             PIC X(20)  VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-STR" USING 1 WS-SKU
           CALL "LYN-RPC-RETURN-TEXT" USING WS-SKU
           GOBACK.
       END PROGRAM stockOf.
```

```bash
lyncb split:plan        # lists the programs with @Service and their files
lyncb service:keygen    # makes keys for signed requests
```

That is a plan, not a split: `@Service` changes nothing while the app runs. To talk to a COBOL app from another program,
give it an [endpoint](endpoints.md).

## Only in C

Signed requests between services, the check of outbound addresses, OAuth helpers, S3 signatures, migrations, and
priorities, delays and unique keys of jobs are in `src/c`, with tests for most. COBOL programs can't call them yet.
