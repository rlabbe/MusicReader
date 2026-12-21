# The .mrb file format

A .mrb file is a text file that describes one book. A book is one PDF made
from several scores and PDFs, in a given order, with a bookmark for each one.
MusicReader reads the .mrb file, converts each score to PDF with MuseScore,
and merges the PDFs into the book.

## Example

```
# Spring concert
book_filename = spring.pdf
outline = on

overture
march.mscz | Grand March
Theme = Variations.mscz | Theme = Variations
"a|b.pdf" | "Part | Two"
"#1 Prelude.mscz"
```

## Lines

Spaces at the start and end of a line are ignored. Each line is one of:

1. A comment: an empty line, or a line that starts with `#`.
2. A setting: a line that starts with a setting name, then optional spaces,
   then `=`.
3. A document: every other line.

## Settings

1. `book_filename`: the file name of the book, in the directory of the .mrb
   file. The default is the name of the .mrb file with the extension .pdf.
2. `outline`: `on` or `off`. On adds a bookmark for each document. The default
   is `on`.

## Documents

Each document line is one document, in book order. Write the file name, then
optionally `|` and the bookmark text. The default bookmark text is the file
name without its extension.

1. Every document must be in the directory of the .mrb file. Directories are
   not supported.
2. A document is a MuseScore file (.mscz, .mscx), a MusicXML file (.musicxml)
   or a PDF.
3. The extension can be left out. `overture` then finds overture.mscz,
   overture.mscx or overture.musicxml. If there is no such score, it finds
   overture.pdf. Two scores with the same name are an error.
4. Names are case sensitive only if the file system is.

## Quoting

Any file name or bookmark text, and the value of `book_filename`, can be
written in double quotes. Inside quotes every character is taken as written,
and `""` stands for one `"`.

Quotes are needed only when the text:

1. contains `|`;
2. starts with `#` or `"`;
3. starts or ends with a space;
4. is a document name that would otherwise read as a setting, such as a file
   named `outline = x.pdf`.

`=` needs no quotes in a document line.
