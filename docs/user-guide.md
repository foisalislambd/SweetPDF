# User guide

SweetPDF is a local PDF editor: open, annotate, organise, OCR, protect and
export without uploading anything. This page is a short operating guide. For
package downloads see the [README install section](../README.md#install).

## Open a document

- Home screen: **Open**, a task tile, or drop a file on the window. PDF, XPS, EPUB,
  CBZ, SVG, Markdown, HTML, plain text and FictionBook all open. Markdown needs
  MuPDF 1.28 (run `scripts/build-mupdf.sh` for 1.28.6 when the distribution package is older).
- Ribbon / Menu: **Open** (`Ctrl+O`).
- Recent list on the home screen: click a path to reopen it.

Encrypted files ask for a password once per open. SweetPDF does not store it.

## The window

| Part | Purpose |
| --- | --- |
| **Home** | Task tiles and recent files when nothing is open. Ribbon and panels stay hidden. |
| **Ribbon** | Commands by job: Home, Edit, Comment, Page, View, Protect, Tools. **Menu** holds file commands and preferences. |
| **Left panel** (`Ctrl+B`) | Pages, bookmarks, comments, forms, embedded files, and layers. |
| **Canvas** | The document. Floating bar: select / pan, zoom, fit. |
| **Right panel** (`Ctrl+J`) | Active tool options, then document properties. |
| **Status bar** | Page number, zoom, layout, theme. |
| **Tabs** | Several documents at once; right-click for tab actions, `Ctrl+Shift+T` reopens a closed one, unsaved changes ask before closing, session restore can bring them back. |
| **Command palette** | `Ctrl+K` — type to find and run any command. *Menu → Help → Keyboard Shortcuts* lists all bindings. |

## Everyday tasks

**Select and copy** — Select tool, drag over text. `Ctrl+C` copies. Double-click
a word, triple-click a line where supported.

**Find** — `Ctrl+F`. Matches highlight across the document; `F3` / `Shift+F3`
walk through them. The `.*` button treats the query as a regular expression.
**Word Count** reports words and characters; **Count Matches** counts a word
or phrase with the same case / whole-word / regex options. Both scan with a
progress dialog you can cancel.

**Markup** — Comment or Home ribbon: Highlight, Underline, Strike, Squiggly,
Draw, Note, Text, shapes including Polygon and Polyline, Callout, Stamp.
Colours and opacity live in the right-hand tool options. The comments panel
filters by text; **Export Comments** saves a summary of all comments, and
**Remove Comments** / **Remove All Links** clear them in one undo step. Links
only open web and mail addresses — other schemes are refused. In the comments
panel, **Resolve** / **Reopen** tracks finished threads, **Reply** answers a
comment (replies stay threaded under it), and a comment's right-click menu
toggles whether it prints with the page or is hidden.

**Edit text** — Edit → **Edit** tool, click a line (or drag a range), type, then
**Enter** or click away. The old glyphs are redacted and the new wording is
written as a FreeText annotation (not a full re-flow of the original font run).

**Pages** — Insert, delete, extract, duplicate, rotate, reverse; drag
thumbnails to reorder. Merge and split live under Page / Tools. Page ranges
accept `all`, `odd`, `even` and lists like `1-3, 7`; **Delete Odd or Even**
removes one side of a scanned booklet. **Crop Box** sets the exact crop
rectangle in points for the current page or every page.

**Layout and zoom** — Single page, continuous, two-page and two-page scroll
are real paged layouts. `Z` zooms to a dragged area, `Ctrl+Shift+Z` to the
text selection, `Ctrl+D` bookmarks the current page.

**Forms** — Forms panel lists fields; fill values in place. Required fields
are counted while empty; read-only, multiline and password fields behave as
the document specifies. Selecting a field also lets you change its
properties: maximum length, required, read-only, editable combo box and
multi-select list. Flatten bakes them into page content.

**Sign** — Draw, type or import a signature and place it on one page or all.

**Protect** — Encrypt with permissions; mark redactions (or **Redact Matches** /
the find-bar redact button) then **Apply**; watermarks.

**Bookmarks** — the Marks panel can add the current page (`Ctrl+D`), add a
child, move an entry up or down, rename or delete it, and filter the list.
**Export Bookmarks** writes the outline to a text file (tabs for depth,
title, tab, page number); **Import Bookmarks** replaces the outline from
such a file, undoably.

**Files** — the Files panel lists and filters embedded files, can attach a new
one, save one out, rename one, and remove one.

**Layers** — the Layers panel shows or hides optional-content layers, locks
a layer so it cannot be toggled, and adds a new layer by name.

**Fonts and scripts** — **Fonts** lists each font's type and whether it is
embedded or subset. **Document JavaScript** lists scripts embedded in the
file and shows their code; scripts can be malicious, SweetPDF never runs
them, and the dialog only removes them (one, or all including open actions),
undoably.

**Page labels** — Page → **Labels** sets the printed numbering from a page.

**OCR** — Tools → OCR. Needs Tesseract language data (for example
`tesseract-ocr-eng` on Debian/Ubuntu); installed languages are listed by name.
Unicode file paths work on Windows, here and everywhere else.

**Properties** — the right panel edits title/author/subject/keywords, shows
permissions, and under **Contents** inspects the document (comments, fields,
attachments, layers, images, fonts, words). It also sets the opening view
other readers should use, views/edits/removes XMP metadata, and saves images
embedded on the current page.

**Export** — Images (PNG/JPEG/SVG), plain text, HTML, a comments summary, or
Office files (Word, Excel, PowerPoint) from Tools / export actions. Dialogs
validate input and remember your last choices. **Import Office** turns a
`.docx`, `.xlsx` or `.pptx` into a PDF you can then annotate and save.

**More tools** — Header and footer, crop, page size, deskew, compare two
documents, batch processing, sanitize / prepare-to-share, grayscale, and
export or remove all comments, all on the Tools tab.

Nothing is written to disk until you **Save** (`Ctrl+S`). Undo with `Ctrl+Z`.

## Shortcuts (common)

| Action | Keys |
| --- | --- |
| Open | `Ctrl+O` |
| Save | `Ctrl+S` |
| Find | `Ctrl+F` |
| Undo / Redo | `Ctrl+Z` / `Ctrl+Shift+Z` (also `Ctrl+Y` on Windows) |
| Go to page | `Ctrl+G` |
| Presentation | `F5` |
| Fit page / width | `Ctrl+1` / `Ctrl+2` |
| Navigation panel | `Ctrl+B` |
| Properties | `Ctrl+J` |
| Command palette | `Ctrl+K` |
| Bookmark this page | `Ctrl+D` |
| Reopen closed document | `Ctrl+Shift+T` |
| Next / previous tab | `Ctrl+Tab` / `Ctrl+Shift+Tab` |
| Zoom area / to selection | `Z` / `Ctrl+Shift+Z` |
| Zoom | `Ctrl` + mouse wheel |

More bindings are listed in the [README](../README.md#keyboard-shortcuts).

## Settings

**Menu → Settings** (or the home screen Settings control): author name for new
annotations, incremental save preference, theme, session restore.

Config location: `~/.config/SweetPDF/` on Linux, registry on Windows,
`~/Library/Preferences` on macOS.
