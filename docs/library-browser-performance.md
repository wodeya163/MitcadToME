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
