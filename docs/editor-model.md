# Editor document model

Historical design record for the editor document model at commit `e4894e0`. The editor and its tests were removed from `wsap_term` at commit `58c9d47`.

The design places the document model between the base library and the UI library without depending on YASL, `wsap_vtcore`, or UI headers.

## Text buffer

`editor_text` is a piece table backed by two byte buffers: the original file buffer and an append-only insertion buffer. Each piece references one buffer, and a weight-balanced tree indexes the pieces while tracking byte count, line breaks, and CRLF pairs per node. Each edit splits the tree at the byte offset and joins a new piece in O(log N) time.

Each piece stores at most 64 line breaks and 8,192 bytes, bounding every line lookup to a short scan. `editor_text_line` reads a single line from the line index, `editor_text_locate` returns the line and byte column of an offset, `editor_text_crlf_count` counts CRLF pairs including pairs spanning piece boundaries, and `editor_text_line_ending` reports CRLF whenever the buffer contains at least one CRLF pair.

## Positions

`editor/position.h` converts between byte offsets and LSP positions. Columns count UTF-8 bytes, UTF-16 code units, or UTF-32 code points, where any code point greater than `U+FFFF` occupies two UTF-16 code units. A byte offset inside a UTF-8 sequence is not a valid position, a column inside a surrogate pair is not a valid offset, and an invalid byte counts as one code point.

## Undo and redo

`editor_undo` manages command history. Each change records its byte offset, removed bytes, and inserted bytes; each group contains one or more changes. Adjacent typing merges into a single group, and adjacent delete runs merge into a single group. `editor_undo_break` closes the active group, and `EDITOR_EDIT_COMMAND` always opens a new group. A new edit discards the redo stack, and `editor_undo_modified` compares the applied group count against the save point.

## Files

`editor_file_save` writes a temporary file in the target directory, flushes the file, copies the target file mode, renames the temporary file over the target, and flushes the directory. `editor_file_state_get` records a file's device, inode, size, and modification time, and `editor_file_check` reports unchanged, modified, or missing state.

`editor_document` binds text storage, undo history, and file state to open, reload, and save files, detect external disk modifications, and restore a document from a recovery journal.

## Recovery journal

The recovery journal is an append-only file starting with eight magic bytes. Each record stores a kind, payload length, payload CRC32, and payload across three kinds: session (path, file state, and base buffer hash), edit (offset, removed length, and inserted bytes), and cursor (caret and anchor).

Replay reads the journal and applies complete records in order onto the base buffer (the file on disk, or an empty buffer for an untitled document), stopping at the first incomplete or corrupt record so the recovered buffer reflects the last complete edit. A clean commit removes the journal file, and saving opens a new journal from the saved file.

## Scope

This layer omits huge-file mode, chunked or `mmap` backing, long-line viewport slicing, binary detection, and non-UTF-8 code pages. It also omits syntax highlighting, diagnostics, folding, bracket matching, and multi-cursor editing, leaving those features to a separate widget layer.
