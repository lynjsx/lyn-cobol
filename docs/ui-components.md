# Ready-made components

```bash
lyncb ui:list
lyncb ui:add DataTable
```

`ui:add` copies the component to `ui/components` (lyn.json's `components`). From then on it is your file: change what you like.

| | |
|---|---|
| `Button` | a link that looks like a button |
| `Card` | a box with a heading |
| `DataTable` | rows with a search field |
| `Modal` | a button that opens a dialog |
| `Toast` | a message that any component can show |
| `Badge`, `StatCard` | a status, a figure |
| `FormField` | a field with its label and error |
| `Tabs` | tabs that switch in the browser |

## Use them

They are in the namespace `App.Components`:

```bash
lyncb ui:add Card && lyncb ui:add DataTable && lyncb ui:add Toast
```

```cobol kit
*> @Use("App.Components")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Stock.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-ROWS            PIC X(8000) VALUE "[]".
       01 WS-COLUMNS         PIC X(200) VALUE '[{"key":"name","label":"Tea"},{"key":"stock","label":"Packs"}]'.

       PROCEDURE DIVISION.
           CALL "LYN-DB-QUERY" USING "SELECT name, stock FROM teas ORDER BY name" "[]" WS-ROWS
           RETURN (
               <main>
                   <Card title="Stock">
                       <DataTable rows={WS-ROWS} columns={WS-COLUMNS} />
                   </Card>
                   <SaveButton />
                   <Toast />
               </main>
           ).
       END PROGRAM Stock.

       IDENTIFICATION DIVISION.
       PROGRAM-ID. SaveButton.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-TOAST           PIC X(256) VALUE SPACES IS CONTEXT "toast".

       PROCEDURE DIVISION.
           RETURN ( <button onClick={MOVE "Saved" TO WS-TOAST}>Save</button> ).
       END PROGRAM SaveButton.
```

They bring class names (`card`, `btn`, `badge`, `data-table`, `modal`, `toast`, `tab`) and no styles: write those in
your stylesheet.
