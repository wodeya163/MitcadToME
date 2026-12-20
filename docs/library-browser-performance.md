# Library browser responsiveness

Opening the installed 799-part catalogue used to synchronously build the
listing and run `library_show` for an intermediate first tile and then again
for the restored selection. On Windows this blocked the UI thread for about
7–8 seconds on every cold window.

The first performance pass:

- fills and restores the grid with selection signals blocked, so no
  intermediate tile loads its details;
- returns the window after the listing, then asks for details after the
  first frame;
- runs a cold `library_show` in `QThreadPool`; the window remains
  interactive while the catalogue is read;
- caches immutable `library_show` answers by URL, library and revision in
  memory, then in `CacheLocation/library-show-v1` for later processes;
- caches parsed installed-library tiles by library revision, avoiding a
  second parse of all 799 manifests for reopening and filtering;
- logs listing and detail times so regressions stay measurable.

Measured on the installed 799-part `mitcad-parts` catalogue:

| Case | Before | After |
|---|---:|---:|
| Window listing ready | about 7.5 s, UI blocked | 0.24–0.50 s |
| Cold detail request blocks UI | about 7.5 s | about 0 ms; loads in background in 7.56 s |
| Reopen in same process | about 7.5 s | 0.25 s listing + 0.11 s detail |
| Reopen in a new process | about 7.5 s | 0.24 s listing + 0.43 s detail from disk |

No `UI not responding for 5 s` watchdog entry appears during the cold load.

## Selected-component detail and repeated searches

The first pass exposed two remaining costs after the window became
interactive:

- a cold `library_show` built configuration tables and read designs for all
  799 catalogue entries even though the picker showed one selected entry;
- every new browser window ran the same `library_search` again.

The second pass:

- lets `library_show` take an optional `component` id. The filtered answer
  contains that component with the same configuration tables and mount
  frames, keeps the library-level metadata, and omits the repeated component
  list from `manifest`. Calls without `component` keep the full answer;
- keys in-memory and on-disk detail caches by the selected component as well
  as URL, library and revision;
- keeps the eight most recent `library_search` answers in memory. Fetching a
  library or removing/adding a source clears them, so the next search reads
  changed repositories;
- uses that search cache in Insert from Library, the BUILD component
  picker's supporting search and the group picker.

Measured on the same installed 799-part catalogue:

| Case | First pass | Second pass |
|---|---:|---:|
| Listing ready, first window in a process | 0.24–0.50 s | 0.10–0.16 s |
| Cold selected-component details, no detail cache | about 7.56 s in the background | about 0.25 s in the background |
| Selected-component details from the new-process disk cache | 0.43 s | 0.08–0.12 s |
| Reopen in the same process | 0.25 s listing + 0.11 s details | 0.023–0.036 s listing + 0.051–0.054 s details |
| Search portion on a repeated query | about 80–100 ms | cache hit, below 1 ms |

The cold selected-component time is for a component whose details have not
been cached before. Switching to another component also asks from the
background and can be superseded by a newer selection; it no longer reads
the designs of the other 798 components.
