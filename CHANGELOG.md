# Changelog

Notable changes, newest first. The format follows [Keep a
Changelog](https://keepachangelog.com/en/1.1.0/).

The number in [`version.md`](version.md) is what a push to `main` releases, and
only when it is greater than the newest tag. GitHub release notes are generated
from commits; this file records the changes worth knowing about as a user.

## Unreleased

Everything below is in `main` and will go out with the next tagged release.

### Fixed

- **Deep-audit fixes** — a line-by-line audit of the whole program fixed, among
  others: tabs closing without asking about unsaved changes, single/two-page
  layouts that behaved like continuous scroll, undo and tab-switching edge
  cases, dialogs accepting invalid input, and links with non-web schemes
  being handed to the operating system (only `http`, `https` and `mailto`
  open now). OCR output and tessdata paths with non-ASCII characters also
  work on Windows now, by staging through a temporary folder.
- **Unicode file paths on Windows** — opening, saving, appending and
  password-checking a PDF whose path contains non-ASCII characters failed,
  because the path was handed to MuPDF in the Windows ANSI code page instead
  of UTF-8. Fixed by bentstan in
  [#5](https://github.com/foisalislambd/SweetPDF/pull/5), with a regression
  test covering open, save, reopen and HTML export.
- **CI and packaging hardening** — a Linux CI failure no longer cancels the
  Windows job, apt installs survive an unreachable mirror, the release
  checksum file no longer hashes itself, and the Windows installer puts
  shortcuts in the all-users profile and refuses to uninstall a folder that
  is not a SweetPDF install.

### Added

- **Review and inspection tools** — comments can be resolved and reopened,
  replies thread under the comment they answer, and each annotation's
  print/hidden flags are toggles in the Notes panel and selection
  properties. Attachments can be renamed, layers can be locked and new
  layers added, and form fields expose property editors (maximum length,
  required, read-only, editable combo box, multi-select list). A *Fonts*
  dialog lists each font's type and embedded/subset state, and a *Document
  JavaScript* dialog lists embedded scripts with their code and removes one
  or all of them — remove-only by design, since PDF scripts can be
  malicious and SweetPDF never runs them.
- **Bookmarks, crop box and counting** — the outline exports to and imports
  from a plain text file, a crop-box editor sets the exact rectangle in
  points for one page or every page, and *Word Count* / *Count Matches*
  scan the whole document with progress that can be cancelled.
- **Command palette and shortcuts** — `Ctrl+K` finds and runs any command by
  typing; a Keyboard Shortcuts dialog lists every binding. `Ctrl+Shift+T`
  reopens the last closed document, `Ctrl+D` bookmarks the current page,
  `Z` zooms to a dragged area and `Ctrl+Shift+Z` to the text selection.
  Tabs have a right-click menu, and closing one with unsaved changes asks.
- **Real paged layouts** — single-page and two-page views now page properly
  instead of scrolling like the continuous layout (which remains, as does
  two-page scroll).
- **More markup** — polygon and polyline tools, squiggly underline, callouts
  and stamps alongside the existing tools. *Export Comments* writes a summary
  of every comment; *Remove Comments* and *Remove All Links* clear them in
  one undo step. The bookmarks, comments and files panels gained filter boxes.
- **Page ranges and order** — ranges accept `all`, `odd`, `even` and lists
  everywhere they are asked for; *Reverse Pages* flips the document order and
  *Delete Odd or Even* drops one side of a scanned booklet.
- **Document inspection** — the Properties panel inspects contents (comments,
  form fields, attachments, layers, images, fonts, word count), sets the
  opening view other readers should use, views, edits or removes XMP
  metadata, and saves images embedded on the current page. Attachments can
  be removed from the Files panel.
- **Export and dialogs** — pages export as SVG as well as PNG/JPEG; OCR
  languages are listed by name; dialogs validate their input and remember
  your last choices. Form fields respect required, read-only, multiline and
  password flags in the panel.
- **MuPDF 1.28.6** — `scripts/build-mupdf.sh` now builds MuPDF 1.28.6 (previously 1.28.5).
  The upstream change in 1.28.6 is the vendored Brotli 1.2.1. The script still
  links system libraries, so that Brotli bump applies when MuPDF is built
  without `USE_SYSTEM_LIBS`. Saves can ask MuPDF 1.28.1+ for a reproducible file
  id, and compress uses the highest compression effort.
- **Search and redact** — the find bar and Protect → Redact Matches mark every
  hit, then Apply Redactions removes the text.
- **Bookmarks** — Move up and Move down reorder an entry among its siblings and
  take its children along. The move is one undo step.
- **Attachments** — a file can be embedded from the Files panel, not only saved
  out.
- **Page labels** — Page → Labels sets the printed numbering (1, i, A, plus a
  prefix) from a chosen page.
- **MuPDF 1.28** — SweetPDF builds against MuPDF 1.28.6 when `scripts/build-mupdf.sh`
  has installed it, and still compiles with the 1.27 packages distributions
  ship. Opening a file now includes Markdown, HTML, plain text and FictionBook.
  Text extraction turns on MuPDF's dehyphenation and accurate glyph boxes.
  Before an edit or a save, the file is scanned with `pdf_check_document`; when
  1.28 repairs the structure, the status bar says so.
- **Find** — the find bar has a regular-expression mode (`.*`) that uses
  MuPDF's search matcher, including case-insensitive patterns.
- **Signatures** — signed form fields are checked with MuPDF and reported as
  valid, invalid, or out of date after unsaved changes.
- **Files and layers** — the sidebar lists embedded files, including file
  attachments that live on a page, and can save one out. Optional-content
  layers can be shown or hidden, and a document's named layer presets can be
  applied.
- **Bookmarks** — outline entries keep the colour, bold and italic the PDF
  specifies. A page can be bookmarked, renamed or removed, and that is saved
  with the file.
- **Saving** — full saves regenerate annotation appearances and pack objects
  into object streams. Linearisation is no longer requested: MuPDF 1.26 removed
  it and later versions refuse the save if it is asked for. Changing an
  annotation's colour, text or box rebuilds its appearance stream.
- **Viewer** — PDF, XPS, EPUB, CBZ and SVG; single, continuous and two-page
  layouts; fit page and fit width; animated zoom and scrolling; thumbnails,
  bookmarks and document properties; clickable links; tabs, recent files and
  session restore; light and dark themes.
- **Text** — character-accurate selection with word and line snapping, copy,
  select all, and a find bar with whole-word and case-sensitive matching that
  highlights every match in the document.
- **Markup** — highlight, underline, strikeout, freehand ink, sticky notes, text
  boxes, rectangles and ellipses with a shared colour and opacity, all saved as
  real PDF annotations, plus a panel that lists them.
- **Pages** — insert blank pages or pages from a file, delete, duplicate,
  reorder by dragging thumbnails, rotate, extract, merge and split.
- **Content editing** — add pictures, replace a picture you placed, add links to
  a URL or another page, and replace selected text by redacting the old glyphs
  and typing over them.
- **Forms** — a panel listing every field with the right editor for its type,
  values written straight into the document, reset, and flattening.
- **Signatures** — draw, type or import a signature and place it on one page or
  all of them.
- **Protection** — AES-128 and AES-256 encryption with per-operation
  permissions, true redaction that removes the content underneath, and
  watermarks.
- **Conversion** — OCR to a searchable PDF through Tesseract, export pages as
  images, plain text, HTML or Office files (Word, Excel, PowerPoint), import
  Office files, printing, and compression.
- **Home screen** — task tiles, a recent-files list with filtering, and a short
  guide. The ribbon and side panels are hidden while no document is open.
- **Undo** — every edit is one step on the undo stack, including page
  operations, which are undone by restoring the document as it was.
- **Packaging and CI** — `.deb` and `.tar.gz` for Linux, an installer and a
  portable `.zip` for Windows, built and released automatically once every
  platform passes. Linux packages carry a desktop entry, AppStream metadata and
  the icon at every size the theme spec lists.

### Known limitations

- Editing existing text replaces it rather than re-flowing the original runs
  with their fonts. Search-and-redact removes matched glyphs; it does not
  rewrite the surrounding line.
- Creating a PKCS#7 signature is not in this build. Signed fields can still be
  checked when MuPDF can read them.
- macOS builds are not produced by CI yet; build from source in the meantime.
