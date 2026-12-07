# TuxOffice status and change history

Office build tested: 16.0.20527.20088, x64. Wine source is in `wine/` (see
[`runner/README.md`](../runner/README.md)); `runner/build.sh` builds the
overlay runner. This log runs from 25 October 2026; newer entries follow the
summary below, newest first.

The rebuilt runner and bundled DXVK are installed and selected in the regular
Office prefix. Prefix registration completed, all six installed graphics DLLs
match the bundle, and the existing default printer was preserved.

The regular prefix passes the Word suggestion-card and resize checks with
window effects enabled. Chart proxy registration is repaired and included in
setup. Expanded tests pass 36 assertions across Word, Excel and PowerPoint,
plus a full Excel chart-editor UI round trip.

The shared window-order cache and CommitNeeded batching experiment was rejected:
its API benchmark speedup did not improve matched desktop scrolling materially.
Source and installed builds retain server protocol 932 and the existing event
behavior. Quiet measurements are in `bench/window-order-2026-10-25.json`.

The 09:33 upgrade adds a separately reproduced DXVK allocation-pool race fix,
correct child-surface coordinates, deferred orphan frame shadows, and Segoe UI
9-point system menu metrics. A newer GPU-child attachment change eliminates
measured ribbon flashes in the test runner. It is **not installed yet**: longer
repeated-tab tests also exposed an intermittent native Office background-layout
crash in `PrefetchAxis::Add`, and cross-app stress testing is in progress.

## Changes in this session

### 6 December 2026 · Scrolling the Word window under the pointer

- With two maximized Word windows, scrolling the one on top scrolled the one
  beneath until that one was minimized. Both windows have the same Win32
  rectangle, and Word sends the wheel to the window `WindowFromPoint` finds
  at the pointer, which answers from the Win32 stacking order. Reproduced in
  the isolated session on 0.2.1: the active window on screen did not move.
  0.2.2, which raises the activated window, fixes this case; the user's
  Word was still running on 0.2.1.
- 0.2.2 still scrolled the wrong window when the pointer was over a window
  that is not active: Word side by side, scrolling over the inactive left
  window scrolled the active right one and the other way round. Windows
  scrolls the window under the pointer whether or not it is active.
- When the pointer enters a window and Win32 finds a window of another
  owner there, the Wayland driver now raises the entered window without
  activating it. With the candidate, all five two-Word scroll steps move the
  window under the pointer only. The
  [stacking regression](../tests/wayland-stacking.py) gains two pointer
  cases, which fail on 0.2.2 and pass on the candidate; the drag-and-drop
  and native dialog focus regressions pass.

### 6 December 2026 · Drops into the program the user is not using

- With Word and Excel side by side, cells dragged in Excel could land in
  Word. Wayland does not tell a program where its windows are, so both
  windows sat at the same Win32 position (live session: Word at 0,22 and
  Excel at 0,0, both 1024 wide), and Wine never changed their Win32
  stacking when the compositor activated one. `WindowFromPoint`, which OLE
  drag and drop uses to pick the drop target, found Word over Excel.
- The Wayland driver now raises the window the compositor activates, with
  its owner and owned windows, as Windows raises a window the user
  activates. With Word and Excel in the isolated session, the activated
  program is now the one found under the pointer in either order.
  [Stacking regression](../tests/wayland-stacking.py) fails twice of three
  on 0.2.1 and passes on the candidate; the drag-and-drop and native dialog
  focus regressions pass.
- Not reproduced end to end in Office: synthetic input could not reliably
  grab Excel's selection border.

Other reports from the same day, investigated, not fixed:

- An Excel chart drawn half as Excel's grey placeholder graphic. The
  placeholder is real: Excel draws it into the sheet's virtual surface,
  then the chart in one update of the chart's rectangle, and the sheet in
  horizontal strips that cross the chart. A lost chart update with a later
  strip update matches the screenshot, but 50 tab-switch and scroll cycles
  did not reproduce it. The surface's IDXGISurface path does not queue an
  update begun before the previous one ended (the device-context path
  does); Office did not do that in the trace.
- Dark one-pixel lines across the Excel grid, 256 device pixels apart at
  fixed screen positions, at some scroll positions only (3 to 9 wheel
  steps down in the test workbook). They match the virtual surface tile
  size. Not reported by the user; cause not found.
- Word scroll bar flicker (one launch) and short scroll stalls: not
  investigated yet.

### 3 December 2026 · Office document filters and OneNote search

- Wine's `LoadIFilter` now follows the registered file filter and opens it by
  extension or by path. The Visio filter extracted both labels from a saved
  drawing in a copy of the installed prefix. Microsoft's loader and Wine's
  loader produced the same chunks on the same drawing.
  [Visio filter regression](../tests/office-ifilter.c)
- Microsoft's loader previously crashed while reading filter registrations.
  Registry query tables now open subkeys relative to the original key, stop
  at the same entries as Windows, and leave caller-owned handles open. The
  registry tests finished with zero failures on x64 and x86. Project passed
  all eight functional checks and Visio passed all five.
- With Microsoft's reference provider, OneNote's `FindPages` prepared its
  query for page text and metadata. Execution returned `CI_E_NOT_RUNNING`.
  OneNote's installed protocol handler opened through `ISearchProtocol2`,
  but the standalone probe yielded no page content. The indexing service
  and `FindPages` remain outstanding. The Word, Excel and PowerPoint filters
  activated, then returned `E_NOINTERFACE` while initializing the SAX reader
  and asking for `IMXReaderControl`.

### 3 December 2026 · Access XML export in the standard prefix

- Access uses the Data Shaping class to prepare the database connection for
  XML export. Wine now supplies that class and lets the configured OLE DB
  provider execute ordinary queries. The regular prefix upgrade registers
  the module for both architectures. A test prefix with Microsoft's module
  installed continued to load it after the upgrade.
- In a copy of the installed prefix, Access exported a table and a saved
  query. The table matched all 1,501 rows and 9,002 field values from the same
  database exported with Microsoft's Data Shaping and cursor components
  under Wine. A filtered export and its separate XSD also matched.
  [Access regression](../tests/functional/access.vbs)
- Access passed all 45 functional checks. The OLE DB database suite passed
  on both architectures with zero unexpected failures. ADO, Project, and
  Visio also passed their checks. General hierarchical `SHAPE` commands
  remain unimplemented.

### 3 December 2026 · Mixed-scale Wayland displays and Project’s File tab

- Maximized windows now use the destination display's pixel dimensions.
  Per-monitor-aware windows receive the new DPI and the corresponding size
  and parent/child notifications. The regression checks 120 and 144 DPI
  and confirms that a custom size survives the 32-bit Wine callback.
  [Mixed-scale regression](../tests/wayland-monitor-move.py)
- Project could freeze after closing the File tab. A duplicate UI Automation
  focus event registration had put the same entry into the event list twice.
  The regression reproduced with the preceding UI Automation DLL in the
  same runner. Registration now keeps one entry per event. On KDE, Wine also
  initializes each app's drag-and-drop device without retrying creation of
  a clipboard window that only the desktop process needs.
- Project and Visio retained their 120-DPI system awareness, used each
  display's geometry, and moved back to the 125% display while maximized after
  opening and closing File on the 150% display. The checks used a copy of the
  installed prefix. [Office File tab regression](../tests/office-file-tab-display.py)
- All 49 document checks across Word, Excel, PowerPoint, Project, and Visio
  passed. So did maximized repaint, clipboard sharing in both directions,
  and file drops on a display above the primary one.
- Publisher passed 143 checks and Outlook passed 28. In the standard test
  prefix, Access passed 43 of 44 and OneNote passed nine of ten. Access XML
  export and OneNote's `FindPages` retained the failures recorded below.

### 3 December 2026 · Moving Office windows between Wayland displays

- Wine now follows the output reported by Wayland when a window moves fully
  to another screen. Previously, Project and Visio retained their primary
  screen coordinates after KDE moved them. Their maximized windows now use
  the output chosen by the compositor.
- Project and Visio reported the correct output while moving from a 125%
  display to a 150% display, maximizing there, and moving back while
  maximized. The standalone check passed on x64 and x86. The Office windows
  still reported the same DPI on both outputs.
  [Monitor movement regression](../tests/wayland-monitor-move.py)
- The maximized GDI repaint check and all three drag-and-drop checks passed,
  including file delivery to a screen above the primary display. All 49
  Word, Excel, PowerPoint, Project, and Visio document checks passed.

### 3 December 2026 · Preserve subfolders in the desktop file picker

- Save As had redirected any folder under the Wine profile's Documents to
  Linux Documents. Project and Visio reproduced this by saving a copy with a
  relative filename. They now save the copy in the nested source folder.
- The picker maps standard folders at the root of the active Windows
  profile to the configured Linux folders. It preserves subfolders,
  custom folders and locations outside the active profile. After declining
  replacement it starts in the exact folder selected before the prompt.
- All eight KDE picker checks passed across x64 and x86. Office's default
  Documents still opens the configured desktop folder, a nested Windows
  folder stays in place, and declining replacement in the Windows Documents
  folder returns there. All 49 document checks across Project, Visio, Word,
  Excel, and PowerPoint passed. [Picker regression](../tests/native-dialog-results.py)

### 3 December 2026 · Save As overwrite confirmation after adding an extension

- When Wine adds a default extension to a filename returned by the desktop
  picker, it checks the final path before returning it to Office. If the
  target exists and the caller requested an overwrite prompt, Wine asks
  for confirmation. Declining reopens the picker in the chosen folder.
- The preceding runner returned the existing file without a prompt. All six
  KDE picker checks passed on the candidate, including declining the prompt
  and saving to a different filename on x64 and x86. Confirming returned the
  requested path after one prompt on both architectures.
  [Picker regression](../tests/native-dialog-results.py)
- Wine's built-in Common Item Dialog suite ran 1,281 checks per architecture
  with zero unexpected failures and 26 expected failures on each.
- Project and Visio opened documents through the KDE picker and saved native
  MPP and VSDX copies. All 49 document checks for Word, Excel, PowerPoint,
  Project, and Visio passed. The GTK backend disconnected with a Wayland
  protocol error on the virtual KWin display, and both apps fell back to
  Wine's picker.

### 3 December 2026 · Office startup when the theme portal is unavailable

- The launcher keeps the current Office theme if the desktop appearance
  portal fails or gives no preference. The portal has one second to answer.
  Previously, a failed query exited the launcher before Office started.
- Project and Visio reproduced the failure with the original launcher. Both
  opened from their desktop entries in an offline copy of the installed
  prefix with the fix. The two apps also opened additional files from a
  multi-file selection while already running. All nine supported apps showed
  a window in the launch regression with a denied theme request. Project
  passed eight document checks, and Visio passed five.
- A test appearance service returned light, dark, and no preference, denied
  access, and withheld a response. The launcher set the expected registry
  values for light and dark and kept the current settings in the other cases.
  An explicit light preference still overrode the desktop.
  [Launch regression](../tests/office-theme-launch.sh)

### 3 December 2026 · Opening saved Outlook messages from Linux

- TuxOffice now associates saved Outlook messages with the Outlook desktop
  entry and passes a single local `.msg` file to Outlook with its `/f` switch.
  The previous runner identified the file as generic OLE storage and Outlook
  rejected the bare path as an invalid command-line argument.
- A saved message with spaces, an accented character, and a percent sign in
  its filename opened by path, file URI, desktop entry, and explicit `/f`
  in the offline test profile. The default file opener used Outlook, and
  selecting two files opened a separate inspector for each. Removing
  integration restored the previous MIME classification.
  [Saved message regression](../tests/outlook-file-open.sh)
- All 28 Outlook functional checks passed after acknowledging the prompts
  for access to synthetic test data. Project passed eight checks, and Visio
  passed five.
- Outlook's earlier navigation resource growth did not reproduce after
  warm-up in 22 rounds through Mail, Calendar, and Contacts. Anonymous
  resident memory and the handle count stayed near their warmed values.

### 3 December 2026 · File drops on displays above the primary screen

- The Wayland driver now passes the full signed pointer position to Win32
  drag-and-drop hit testing. The previous runner changed negative positions
  to zero, which put the drop outside windows above the primary screen.
  The original packed message remains available for older drivers.
- At 125% scale, all three drop regressions failed on the previous runner
  with the target above the primary screen. The candidate passed on that
  layout with both x64 and x86 receivers and passed on a single display.
  Word and Visio opened documents dropped onto windows on the upper
  screen. A display to the left of the primary screen remains unverified.
  [Drag-and-drop test](../tests/wayland-drag-drop.py)
- All 49 document checks for Word, Excel, PowerPoint, Project, and Visio
  passed. Background clipboard transfer passed in both directions.

### 3 December 2026 · File drops into Windows applications

- Wine now keeps a COM apartment available while resolving a registered OLE
  drop target on the Wayland event thread. The target's `DragEnter` response
  takes effect immediately, so the user can release the mouse without moving
  it again. A completed drop no longer triggers an extra `DragLeave` callback.
- Legacy file drops now send `WM_DROPFILES` to the window that registered to
  accept the files and report coordinates relative to that window. The new
  Wayland regression reproduces the failures on the previous runner and
  verifies delivery, immediate OLE drops and cancellation. [Drag-and-drop test](../tests/wayland-drag-drop.py)
- Word, Excel, PowerPoint, and Visio opened documents dropped from a native
  Wayland app, including filenames with spaces, an accented character, and a
  percent sign.
  Project's Gantt view rejected an MPP drop. The same file opened through the
  normal launcher. Project's Windows drop behavior remains unverified.
- The Wine OLE drag-and-drop suite ran 349 checks on each architecture with
  zero unexpected failures and 42 marked todo on each. All 49 document
  checks for Word, Excel, PowerPoint, Project, and Visio passed, and the
  background clipboard test passed in both directions.

### 3 December 2026 · Wayland clipboard and Project and Visio editing

- KWin advertises `ext-data-control-v1`. Wine now uses it to synchronize
  clipboard data in the desktop process, so the Windows window does not
  need focus for text to reach a Linux application or the reverse. The
  regression test reproduces both failures on the preceding runner and
  passes both ways on the candidate. [Clipboard test](../tests/wayland-clipboard.sh)
- In a copy of the installed Office prefix, Project exported a Gantt chart
  to PDF and a three-task schedule to XML with both dependencies intact.
  Copied tasks reached Excel and a native Wayland clipboard reader. Visio
  copied two shapes and their glued connector to another page, pasted an
  enhanced metafile into Word, and exported the drawing to PDF and SVG.
- Project passed all eight document checks and Visio passed all five.
  Word, Excel, and PowerPoint passed all 36 checks on the updated driver.
- In two runs at 125% scale, median input-to-draw time was 2–4 ms during
  Project scrolling and 2–2.5 ms during Visio zooming. The preceding runner
  measured 3–4 ms and 2.5–3 ms in the same tests. These runs compare two
  TuxOffice runners on the same hardware and virtual Wayland display.
- Project's default PDF date range clipped the last milestone label in
  this fixture on both runners. Extending the export range rendered the
  full label. The default layout still needs a Windows comparison.

### 3 December 2026 · OLE DB initialization and Access XML export

- Wine's `IDataInitialize` now wraps providers that register an OLE DB
  services mask and support COM aggregation. The wrapper supplies the
  registered `OLE DB Services` default and handles `Persist Security Info`.
  A direct comparison with Microsoft's OLE DB implementation matched the
  Access provider's property values, metadata, and invalid-type response.
- Access passed all 44 functional checks with Wine's `oledb32.dll` in an
  isolated copy of the installed prefix. The XML export matched all
  1,501 rows and 9,002 field values in a reference export from the same
  database using Microsoft's ADO and OLE DB implementations. The test
  still used Microsoft's Data Shaping and cursor components.
- The OLE DB database suite ran 261 checks per architecture with zero
  unexpected failures. ADO passed nine checks, Project passed eight,
  and Visio passed five in the isolated prefix.

### 3 December 2026 · ADO command execution and Access XML export

- Wine's `ADODB.Command.Execute` now sends synchronous, unparameterized
  text commands through the connection's OLE DB session. It returns a
  forward-only recordset for a query and the affected-row count for an
  action command. Commands that discard their results avoid creating
  a rowset.
- Microsoft's Access export provider expects the outer COM object that
  native ADO supplies when it executes a query. Wine now supplies that
  object and keeps it alive until the rowset's interfaces are released.
  This fixed an access violation that had left a partial XML file.
- With Microsoft's Data Shaping, OLE DB services and cursor components
  temporarily available in an isolated copy of the installed prefix,
  Access passed all 44 functional checks. All 1,501 exported rows and
  their field values matched a second export through Microsoft's ADO.
  The standard prefix still needs the provider and cursor components
  for XML export.
- The typed ADO macro passed all nine checks, including command reuse and
  affected-row counts. Wine's ADO suite ran 1,012 checks per architecture
  with zero unexpected failures and one skipped case per architecture.
  The Access ODBC driver also passed a direct OLE DB check that discarded
  a SELECT result and re-executed the query for a rowset. Project passed
  all eight checks and Visio passed all five.

### 3 December 2026 · Access XML export and C++ exception handling

- The Windows 11 build 26100 Data Shaping provider imports
  `__CxxFrameHandler4` from 64-bit `msvcrt.dll`. The preceding runner stopped
  on that missing export when the provider threw an exception. The base CRT
  now uses Wine's existing handler and its own thread-local exception state.
  With the candidate, Access handled the exception, returned error 0x7B2C
  and quit normally.
- Access still needs a Data Shaping provider in the standard prefix. With
  Microsoft's provider temporarily registered in the test prefix, the
  export reached `IDBInitialize::Initialize` and returned 0x80040E21.
  The older provider rejected Access's 64-bit window-handle property.
  Presenting that property as a 32-bit value made the provider accept it,
  but initialization failed with the same error.
- The Wine C++ runtime and signal tests ran 1,283 checks across x64 and x86
  with zero failures and four existing expected failures. In the snapshot
  of the installed Office prefix, Access passed 43 of 44 checks, Project
  passed all eight, and Visio passed all five.

### 3 December 2026 · Maximized GDI repaints

- OneNote could keep displaying an old Find on Page query after accepting
  new input. Moving the maximized window to the work-area origin caused
  Wine to trim its GDI buffer to the screen width. The Wayland viewport
  still needed the pixels under the frame, so ordinary repaint commits
  were rejected. The backing surface now retains room for a normal
  maximized frame and fractional-scale rounding. Unusually large windows
  still use the screen crop.
- At 125% scale, OneNote displayed the full 12-character search query,
  then replaced it with `body` and showed one match. A standalone GDI
  regression reproduced the stale repaint on the preceding runner at
  125% and passed on the candidate at 100%, 125% and 150%.
- The rebuilt runner passed all 36 Word, Excel and PowerPoint checks,
  eight Project checks and five Visio checks. OneNote passed nine of ten
  automation checks, with `FindPages` still returning 0x80020009.

### 3 December 2026 · OneNote search and RPC proxy initialization

- OneNote's `FindPages` asks for the Windows Search OLE DB provider
  `Search.CollatorDSO`, which the standard runner lacks. With Microsoft's
  provider and Structured Query parser temporarily registered in the test
  prefix, RPC tried to rewrite an already initialized delegated proxy table
  in a read-only section. It now preserves those tables and still fills in
  delegated methods for writable tables. The read-only case reproduced the
  crash on both architectures before the change. The complete proxy and stub
  suite ran 216 checks per architecture with zero failures and two existing
  expected failures.
- With the fixed RPC runtime, the Windows 10 build 19041 search components
  progressed to the unimplemented `RtlSubscribeWnfStateChangeNotification`.
  Build 10240's components returned the same invalid-query error as the
  standard runner without crashing. The test now checks that `FindPages`
  returns the new page's ID. OneNote still passes nine of ten automation
  checks with the standard runner, including the notebook and PDF round trip.
- OneNote's offline Find on Page highlighted `Body` and reported one match.
  Replacing a longer query left stale text before the new query in the visible
  field, even though the RichEdit control returned the correct four letters.
  The same runner passed all 36 Word, Excel and PowerPoint checks, eight
  Project checks and five Visio checks.

### 3 December 2026 · Access database compaction

- Access could compact a closed database until `CurrentProject.Connection`
  had been read. The ADO wrapper incremented the reference counts of the
  data source and session Access handed it. Testing with Microsoft's ADO
  library showed that the wrapper takes ownership of the supplied references.
  Wine now releases those references when the wrapper closes or is destroyed,
  so Access's database engine can close the file before compaction.
- Access passed 43 of 44 checks in the installed-prefix snapshot. The test
  now reopens the compacted file and reads its rows and saved form. XML export
  still returns 0x7B2C. The typed ADO macro passed all seven checks. The ADO
  lifetime fixture passed all nine cases on both architectures, and the Wine
  ADO suite reported zero failures on both.
- Clicking Compact and Repair Database on the ribbon reduced a 3,629,056-byte
  fixture to 368,640 bytes on both runners. The candidate's compacted file
  retained the remaining row and its 3,500-character field. Calling
  `DoCmd.RunCommand` with the same command in the automation-created Access
  instance returned success without reducing the file's size on either runner.
- A separate XML export probe reached Microsoft's 64-bit Data Shaping Service
  (`msadds.dll`) after temporary registration in the snapshot. The export
  still returned 0x7B2C with Wine ADO and with Microsoft's ADO. The provider
  used a test fixture in place of its missing resource DLL.

### 3 December 2026 · Dashed outlines and the Office suite

- Direct2D now joins the first and last runs when a dash crosses the
  closing corner of a figure. A dash covering the entire perimeter closes
  normally. Dotted outlines draw a dot at the initial phase. The gap and open
  path cases retain their caps, and translucent joins keep even coverage.
  Microsoft's Direct2D 10.0.10240 stroke hit-testing provided reference
  points for the corner, gap and dot cases. The previous runner failed four
  of the new pixel assertions. The updated runner passed all 19 assertions
  in both 32-bit and 64-bit tests.
- With a snapshot of the installed prefix, the updated runner passed all
  36 Word, Excel and PowerPoint checks, eight Project checks, five Visio
  checks and 28 Outlook checks with an offline local profile. Access passed
  all 24 forms and reports UI checks. Publisher passed all six inline
  picture-picker UI checks, including opening the native dialog, cancelling
  and inserting a picture.
- On the baseline runner, Publisher passed all 143 automation checks.
  Access passed 42 of 44 checks, including Excel import and database close.
  XML export still returned 0x7B2C and compaction still reported the file in
  use. OneNote passed 9 of 10 checks, with the existing `FindPages` failure.

### 3 December 2026 · Project and Visio rendering and document tests

- Tested Office build 16.0.20527.20088 with a snapshot of the installed prefix
  and a candidate runner. Project's Gantt Chart and Timeline labels now render
  vertically and in full at 100%, 125% and 150% on Wayland. Wine now evaluates
  the composition matrices that rotate the labels and snaps GDI-compatible
  glyph placement after kerning. At the size Project requested at 125%, the
  Gantt label's measured width matches Microsoft's DWriteCore.
- The Project document test creates and calculates a finish-to-start dependency
  and verifies it after reopening the MPP. The Visio test saves and reopens a
  VSDX with labelled shapes and a glued connector and exports it to PNG.
  Visio also displayed the drawing at all three scales and rendered a print
  preview at 125%. The scripts run through `tests/functional/run.py` with
  `project` and `visio`. Word, Excel and PowerPoint passed all 36 existing
  document checks with the candidate.
- In two runs per runner at 125%, median input-to-draw time was 3–4 ms in
  Project's 260-task scroll test and 2–3 ms in Visio's zoom test. The candidate
  showed its first window in 0.64–1.03 s for Project and 1.11–1.23 s for Visio.
  These are measurements against the installed TuxOffice runner on the same
  virtual Wayland display. A matched Windows desktop run is still needed.

### 2 December 2026: Project and Visio in TuxOffice 0.2.0

- The installer offers Project and Visio independently. On an existing
  installation the add-ons use the same Click-to-Run build and channel. Setup
  checks the requested product IDs and executables before reporting success.
- A clean prefix installed both products on Current Channel build
  16.0.20625.20174. Separate Project and Visio installs into an existing
  16.0.20527.20088 prefix preserved the build, suite product and excluded
  apps. Setup closes OneNote's background notification helper, which held
  the package lock. When the Click-to-Run mutex survives a previous
  installation, setup ends the Wine session and retries once. Windows
  applications can veto that shutdown.
- Both apps opened together in an isolated Wayland session at 125% scaling.
  The concurrent launch exposed a race copying Office's certificate helper.
  The first launcher now imports the roots while the second waits and reuses
  the result. Project ships a bitmap icon resource, which TuxOffice now
  converts to PNG. Project `.mpp` files resolve to the Project desktop
  entry, and Musepack files with the same extension retain their audio type.
- On 16.0.20527.20088, Project displayed the tasks in a modern `.mpp`
  schedule and Visio displayed a `.vsdx` workflow with labels, connectors
  and stencils. Visio's print preview rendered the drawing. The label
  at the left edge of Project's Gantt Chart view is still clipped at 125%.
  Both apps ran in reduced functionality mode with the test account.
  Editing, saves and licensed features still need an entitled account for
  testing. A matched native Windows baseline is still needed for visual
  and performance comparisons.
- Adding the products brought back Microsoft's activation wizard for the
  existing suite in the test prefix. After closing the wizard, the Word,
  Excel and PowerPoint regression suite passed all 36 checks, including
  document round trips and PDF export.

### Direct2D and window rendering

- **Charts and shapes antialiased** (Excel's chart lines looked heavier than in
  Office). Checked against Office's own PDF and PNG export of the same
  workbook: Wine drew all Direct2D geometry with one sample a pixel, where
  Direct2D's default (`D2D1_ANTIALIAS_MODE_PER_PRIMITIVE`) shades each pixel by
  how much the shape covers. So a 2.25 pt chart line filled 4 whole pixel rows
  with stairs along every slope, and a 0.75 pt gridline a whole row. Geometry
  is now drawn into an 8-sample coverage mask and the brush painted through it.
  Pixel-aligned rectangles skip the mask, and `ALIASED` mode is unchanged.
  The lines stay about 4 pixels wide at 125%, as in Office's own PNG export:
  Office rounds chart stroke widths to whole device pixels itself (3.75 to 4,
  1.25 to 1).
  Two shape errors found on the way:
  - Each cubic Bézier was drawn as one quadratic, which can't keep both end
    tangents. An ellipse (4 cubics) came to points at its ends, with rows up
    to 3.6 px off, filled and stroked. Cubics are now split into up to 4
    quadratics, to within a thousandth of the curve's size.
  - Stroking a straight join (three points in a line, or the pieces of a
    split curve) drew a 25-unit spur along the path, meant for a path that
    turns back on itself.

  `tests/d2d-antialias.c`: 13 checks, all pass; 0.1.41 fails 9 of them.
  d2d-effects, d2d-shared-context (500 frames, none wrong), d2d-source-rect
  and office-suite (Word 11, Excel 17, PowerPoint 8) pass. PowerPoint shapes
  match its PDF export. Wine's own d2d1 tests give the same failures and
  todos as on 0.1.41. Their windowed tests sometimes stall waiting for a
  present in the nested session, on both builds; `test_dc_target` did on
  0.1.41 and was left out.
  Cost: 400 antialiased lines and ellipses, about 10 ms a frame against
  5-7 ms (about 13 µs a shape). Building a filled path of 400 cubics: 19 ms
  against 9. The fill's crossing and overlap searches now skip pairs of
  segments whose boxes are apart, without which the split cubics took 428 ms.

- **Open: Excel's sheet slightly stretched.** At 125%, KWin rounds a
  subsurface's position and size separately, so a size 2 device pixels over a
  multiple of 5 can't be shown exactly. Excel's sheet (a GPU child 1302 px
  tall at y 270) is shown 1303 px tall, stretched by 1/1302, so cell
  gridlines and chart lines blur more towards the bottom. Cropping to 1302
  instead left 1-pixel seams at rows 222, 269, 1571 and 1572. A fix probably
  needs the GPU child's swapchain a pixel larger, filled from its edge, and
  shown 1:1. The ribbon (222 px) has an unreachable size too. Separately,
  some ribbon label surfaces sit at half-pixel x positions (307.5, 412.5,
  1532.5), which may blur them.

- **Office's frame at every window size** (the 1-pixel frame still went
  missing on the right or at the bottom at some sizes). At 125%, a GPU
  child's size can't leave 2 device pixels over a multiple of 5, so at one
  width or height in five the child covered a pixel more: the frame. Word's
  right edge failed at widths 1524, 1529, 1534, ...; PowerPoint's bottom at
  heights 1188, 1193, 1198, .... Falling a pixel short instead showed the
  window surface under the child (a dark seam), and Office's overlay of GDI
  children covered the frame the same way. A strip above the client surfaces
  along the right and bottom of the client area now shows the frame's own
  pixels, placed with each commit of the window's buffer and transparent where
  the frame has no exact position (`ea7297f`). Word (20 sizes), PowerPoint
  (14) and Excel: every pixel of all four edges lit, no seam inside. During a
  live drag the frame is missing in 8-10% of frames, where Word's buffer for
  the new size has no frame yet (0.1.40: about 80%). Maximized edges are
  unchanged (nothing above 41).
  A held-back buffer still left the window's new size pending, which a restack
  committed: PowerPoint's restore stretched for a frame in 3 of 6 restores at
  1500x960, now 1 of 6 (`5d27baf`). The remaining one is a frame of KWin's
  restore animation, not yet explained.
  office-suite (Word 11, Excel 17, PowerPoint 8) and both multi-app smoke
  rounds pass.

- **No light frame around Office's windows** (a grey 1-pixel line showed on
  some edges of a window and not others; a maximized window had a grey line
  and a 3-pixel band along every edge of the screen). Office, which tells it
  runs on Windows 10, draws its own 1-pixel frame (`#7A7A7A`) in a 1-pixel
  non-client area. Two causes:
  - GPU children were cropped to their toplevel's window, not to its client
    area as Windows clips children. Word's document view reaches 1 pixel past
    the frame on the right and 30 below it, so it covered the frame there,
    leaving the line on the left, the top and beside the navigation pane:
    the line was complete on 2 sides of 4. Now it is complete on all four
    (`37b905d`).
  - Windows places a maximized window's frame outside the monitor (Word at
    -4,-4, 2568x1608 on a 2560x1600 screen) and Office insets its client
    area by it. The driver resized maximized windows to the compositor's
    size, which brought the frame onto the screen. A Win32-maximized window
    now keeps its rectangle, a maximize the compositor starts adds the frame
    as Windows does, and the surface shows the window without that frame:
    the buffer is cropped by a viewport source, so pixels stay one to one at
    125%, and every surface coordinate (subsurfaces, overlays, popups,
    pointer, drag and drop, text input) is offset by the crop. Nothing
    brighter than 41 (`#292929`) is left on any screen edge, maximized by
    Office's button or by KWin; the bottom row is that colour because Wine
    reports an auto-hiding taskbar and Office, as on Windows, leaves a pixel
    for it. Pointer positions and context menus land where they did. The
    crop first stretched the restored window over the screen for a frame in
    2 of 3 restores (0.1.39: 0 of 4): on restore, the window surface flushes
    its new, smaller buffer before the new rectangle reaches the driver, and
    it was shown with the maximized crop and size. Such a buffer now waits
    for the rectangle: 0 of 5 (`d3abfa4`).

  The frame itself is Office's: told it runs on Windows 11 (version and
  `DWMWA_WINDOW_CORNER_PREFERENCE` answered), Office stops drawing it and
  asks DWM for a `#616161` border and `#292929` caption instead, which Wine
  does not implement, so Wine's own classic frame (white) showed; not
  pursued. The installer warned that no Vulkan driver was found on systems
  without `/etc/vulkan`: one `ls` of both folders failed when either was
  missing. It now looks in the loader's folders one at a time (`03f913e`).
  office-suite (Word 11, Excel 17, PowerPoint 8), both multi-app smoke rounds
  and the PowerPoint edge drag pass with no white.
  Measured with native-resolution captures in the isolated session (scratchpad
  helpers `framegeo.c`, `edges.py`, `maxedges.py`, `wordcheck.sh`).

- **Resizing, maximizing and restoring are smooth, with no white** (dragging a
  window's sides did nothing, only Meta + right drag resized; a white band
  followed the edge being dragged; maximize and restore from Office's own
  caption buttons showed white panes for about 200 ms). Five causes:
  - Office resizes its frame from the shadow strips around it, which are
    subsurfaces of the frame: the press was on another surface, so the driver
    gave the compositor no serial and KWin ignored the resize. The press on a
    strip now starts it (`f6edd28`).
  - Office maximizes and restores with ShowWindow, so Win32 changes size first
    and only then asks the compositor. The configure that answered waited for
    PowerPoint's message loop, busy laying out the new size: meanwhile its GPU
    children showed at the new layout over the old, unpainted (white) surface.
    A configure bringing the state the window already has is now applied on
    the event thread at once (once per serial; a maximized window, which Win32
    makes 8 px larger than the monitor, still gets the exact size from the
    window thread) (`c84b95a`).
  - New window surfaces started white and Office never paints its frame's.
    A top-level window's new surface now starts in its class brush, which for
    Office follows its theme (`0a0a0a` in Black); with DPI scaling the scaled
    surface is kept and only its driver surface is new, which is filled too
    (`cbd7da7`).
  - The composition layers (Office's DComp drawing) cleared to white wherever
    no visual drew, as in the new part of a layer before Office lays out its
    visuals; Windows shows the window beneath there. They now clear to the
    top-level window's brush (`8473dc3`).
  - A maximized MDI child (PowerPoint's document window) had its 3D frame
    drawn inside the MDI client while that had grown and the child had not yet
    followed: a white line stayed at the old edge at every step. The frame of a
    maximized MDI child lies outside the MDI client by design and is no longer
    drawn (`3070c18`).
  - Found on the way: committing a GPU child's surface to apply a crop while
    its Vulkan present was in flight is a protocol error with explicit sync
    (KWin ended PowerPoint while it maximized); such a commit is now left to
    the present (`8741573`).

  `tests/mdi-max-frame.c` (`1472a58`) moves a maximized MDI child inside a grown MDI
  client: 0.1.38 draws its frame there (white, white, white, grey), now the
  client's colour shows. office-suite (Word 11, Excel 17, PowerPoint 8) and both
  multi-app smoke rounds pass; Word's edge drag, maximize and restore show no
  white either. Not checked: a light Office theme (the test prefix's Office is
  set to Black, which overrides the system setting). Seen on the way, also in
  0.1.38: a new Excel workbook's cells are white until a click after a restore
  turns them dark.

  Holding the grown window until its GPU children had presented was tried and
  dropped: KWin then stalled its maximize animation and Office only resized
  its ribbon after the window was shown. Measured in the isolated session
  (dark theme, 125%) with burst captures at 60-300 frames/s (helpers in
  `~/.cache/tuxoffice-validation/bin`: `maxrest.sh`, `edgedrag.sh`,
  `edgewhite.py`, `thinlines.py`): before, a restore showed 41% of the desktop
  bands white for 3 frames, a maximize 69% for 15 frames, and an edge drag a
  white band in 4 of 69 frames; with the surface fill alone, a white or light
  grey strip still reached the window edge in 26 of 967 frames of a full-size
  edge capture, with the layer clear too a thin white line remained in 28 of
  940; now none in any of them, and maximize and restore change monotonically.
- **Released as 0.1.39** (dist/0.1.39).

- **PowerPoint's Screen Recording records** (Insert > Screen Recording; the
  area chooser took no drag, then the recording failed or stayed empty).
  In order of discovery: the area chooser went into PowerPoint's window,
  which then minimized, because an unowned tool popup is hosted in the
  window under its centre (`581a37a`; a popup covering the whole window is
  an overlay of its own); the outline over it kept the pointer, as a window
  made click-through after it was shown kept its input region (`47947b1`);
  the microphone goes through the Voice Capture DSP in filter mode, which
  Wine lacked (`34c295b`: Proton's mfwmaaec, backported in a Codex session
  on 28 November, finished here; it refused input while its resampler held
  output, which ended the recording in the countdown); the MP4 sink got AAC
  without codec data and could not start (`e2c4dbd`); and Wayland gives no
  screen pixels at all. Screen reads (BitBlt from GetDC(0) or
  CreateDC("DISPLAY")) now go through the desktop's ScreenCast portal over
  PipeWire (`67a7d10`, `67512f9`): the user picks the screens once, the
  portal's restore token in the prefix keeps the choice (also across
  sessions), and a full 2560x1600 read takes 2.5 ms. Only the recorder or a
  read of a whole monitor starts a capture, so small UI reads never bring up
  the chooser. The portal's cursor metadata answers GetCursorPos while the
  pointer is over no window of the process: the recorder's toolbar, the only
  way to stop (its Win+Shift+Q hotkey cannot be registered), appears when the
  pointer reaches the top of the screen. Checked in the isolated session with
  the capture fixture: area, record, stop, the video is inserted and plays
  back the recorded windows. **Screen Clipping** works through the same path
  (the clip shows the windows under it).
- **Minimize works** (any app's Minimize button left a 160x37 scrap of the
  title bar on the screen, and a restored window came back half off the
  screen): windows are minimized in the compositor and restored from the
  taskbar; a window the application restores itself is activated, or shown
  again when the compositor refuses (`49f9296`). Restoring also left
  PowerPoint's slide list, slide, Designer pane and status bar white: a GPU
  child cropped to one pixel while its window was iconic kept that crop until
  its next present (`7a1b2b9`).
- **Tests:** `tests/screen-read.c` (reads and times screen reads),
  `tests/mf-aec.c` (the DSP as the recorder drives it; the old code refused
  33 of 150 inputs). office-suite (Word 11, Excel 17, PowerPoint 8) and both
  multi-app smoke rounds pass on the candidate. The isolated session no longer
  lets its portal start the desktop's ksecretd (`d727954`). Packages build with
  and recommend libpipewire (`bb4c685`).
- **Released as 0.1.37** (`056d851`, dist/0.1.37).
- **The Eyedropper picks the slide's colours** (it picked white everywhere):
  it reads the document window's DC with GetPixel, and a window surface has
  only the background under what DirectComposition draws. Window DC reads
  that the GPU draws over now come from the screen, and a colour pick may
  start the capture (`5e4d93c`): RGB(21,96,130) "Dark Teal" over a teal
  rectangle, and a white shape picks up another shape's teal. Only a read
  under the pointer, over a window of the process, starts a capture: Word,
  Excel and PowerPoint read one pixel at (0,0) while exporting a PDF, and a
  first version that let any few-pixel read start one blocked the export on
  the chooser (office-suite caught it).
- **The screen sharing prompt names the app** ("Microsoft PowerPoint"): the
  portal names it after its systemd scope, which from a terminal was the
  terminal's; the launcher gives itself an `app-tuxoffice-<app>` scope there,
  as the menu does (`e037bcc`). Restore tokens are per program, as the portal
  ties each to one app (`3fdee85`).
- **winedmo and FFmpeg, no change:** Soda's winedmo.so needs FFmpeg 6
  (libavutil.so.58) and does not load with FFmpeg 7 or later. Every source
  that uses it (MP4, ASF, AVI) then falls back to GStreamer, which plays the
  screen recordings, so bundling FFmpeg 6 would add size and codec licensing
  questions for no gain.

- **PowerPoint's Record tab records** (from the feature audit: Record > From
  Beginning / From Current Slide crashed on the `MFCreateAggregateSource`
  stub). Recording the camera and microphone needed, in order of discovery:
  the aggregate source (`7d198e5`); an AAC encoder (`f2d9329`, PowerPoint
  dropped the recording with `MF_E_TRANSCODE_NO_MATCHING_ENCODER`); three
  MP4 muxing fixes (`0852fb7`: AAC codec data lost, the work queue thread
  blocked in the muxer, x264enc's 1000-hour offset); capture samples stamped
  with the system time as on Windows (`c97de11`, PowerPoint subtracts the
  Record time from camera frames); `MFGetSystemTime` overflowing after 25.6
  hours of uptime (`3150227`, breaks every MF presentation clock); writer
  output buffers sized by an audio block, which made Finalize take tens of
  seconds (`aa9ffe3`); and the H.264 encoder created ahead, as NVENC's first
  instance takes 2 s inside Wine (in `7d198e5`). Checked in the isolated
  session with the capture fixture: the slide gets the camera bubble and the
  embedded `media1.mp4` holds H.264 640x480 (test bars) and AAC with the
  tone, video from 0.57 s (Record-to-first-frame setup), audio from 0.
  `tests/mf-aggregate.c`, `tests/mf-record.c` (also resampled to 44.1 kHz,
  Finalize 0.03 s) and `tests/mf-capture.c` pass; Wine's mfplat,
  mfreadwrite, mf topology and transform tests match the 0.1.35 runner (the
  transform run needs the new AAC encoder test skipped: it compares against
  Windows' bitstream and 88 frames, ours gives 90 and the harness then
  crashes). The studio's tour pages 2-4 show no illustration (unchecked).
- **Insert > Audio > Record Audio records** (audit item: the Record Sound
  dialog never started). The audit blamed MCI; the dialog actually records
  through Media Foundation into an `.m4a`. Two fixes: the sink writer had no
  container for `.m4a` and mistook unknown extensions for AVI (`5ec4718`),
  and file byte streams ignored `Close`, so the file stayed locked after the
  writer finalized and PowerPoint, opening it at OK, got a sharing violation
  and dropped it (`3fbd92f`; Wine's own test for this now passes). Checked in
  the isolated session: the length counts up, Play works, OK inserts the
  speaker icon, the saved `media1.m4a` is 3.7 s of AAC with the tone. The
  MCI length bug was real too and is fixed (`e2e2772`, `tests/mci-record.c`).
- **Read Aloud: not fixed, findings only.** Every prefix lists two Proton
  voices (`ProtonTTS_libritts-r_3`/`_14`, from wine.inf) whose engine,
  `protontts.dll`, Soda never built, so SAPI finds voices it cannot
  create. Built against Piper (rhasspy/piper `9d06b749`, "Build piper as a
  library; add C API", with the piper-phonemize release's onnxruntime
  1.14.1 and espeak-ng) and registered, the engine speaks: `ISpVoice::Speak`
  gives 2.5 s of 22 kHz audio for a sentence. It needs `PROTON_VOICE_FILES`
  (the directory of `en_US-libritts_r-medium.onnx`, 78 MB) and
  `ESPEAK_DATA_PATH`. But Word's Read Aloud never called it: signed in, it
  asks AugLoop for cloud voices, and without a token says "To choose what
  voice you hear while using Read Aloud, sign in" and stops. Not shipped:
  about 36 MB of libraries plus the voice, espeak-ng is GPL-3.0, and no
  Office feature was seen using it. Cloud Read Aloud runs on the new
  MessageWebSocket and should be checked signed in. The Speak automation
  objects also lack `ISpeechObjectTokens::GetIDsOfNames`.
- **The launcher started nothing on the first signed-in launch** without
  Segoe UI (`deb23e8`, in 0.1.35): under `set -e`, reading the
  not-yet-written `cloud-fonts-attempt` stamp ended the script with status
  1 and no message. Found starting Word in the validation copy.
- **Dictate listens** (audit item: "interrupted the audio stream"). With
  MediaCapture and MessageWebSocket (below) the Dictate toolbar opens with a
  live microphone and the AugLoop session streams. No text arrives in the
  parity copy: it has no tokens (below), Word reports host auth to AugLoop
  and reconnects about 50 times a minute. The validation copy has tokens,
  but its account is a work account whose ribbon has no Dictate, and its
  WebView2 is 109, so Coach's pane stays blank there. Transcription and the
  Coach report still need a check on a current prefix signed in with a
  personal account.
- **Insert > 3D Models works** (audit item: PowerPoint and Word said "An
  error occurred while importing this file"). Office converts the model in
  an AppContainer, its isolated conversion environment, running
  `model3dtranscoderwin32.exe`. Four gaps, in order: no AppContainer
  profiles (`9c80116`, `CreateAppContainerProfile` was `E_NOTIMPL`);
  objects created without a security descriptor reported a NULL DACL, which
  Office reads to add the container and crashed on (`acc2ff5`);
  `UpdateProcThreadAttribute` refused the security capabilities attribute,
  and the child's TEMP must be the container's `AC\Temp`, where Office
  leaves the model (`418b561`). Processes are not confined. Found on the
  way: a killed or crashed COM server stayed registered in rpcss, so the
  next `CreateObject("PowerPoint.Application")` failed with
  `RPC_S_SERVER_UNAVAILABLE` until the prefix restarted (`2368921`).
  Checked in the isolated session: a red Suzanne `.glb` renders shaded in
  PowerPoint (slide and thumbnail) and inserts in Word; after killing
  PowerPoint the next automation call starts a new one.
  `tests/appcontainer.c` passes; advapi32 security, kernel32 process,
  userenv, compobj and marshal tests match the 0.1.35 runner.
- **Presenter Coach runs a rehearsal** (audit item: Slide Show > Rehearse
  with Coach said Coach was not available). It needs four Windows Runtime
  pieces Wine lacked: `IContextCallback::ContextCallback`, through which
  C++/WinRT resumes every coroutine (`898d2a3`, was `E_NOTIMPL`); the rest of
  `DataWriter` (`d6fc5f9`); `MessageWebSocket` with `DataReader` on WinHTTP's
  WebSocket (`e6e728c`), for the AugLoop session and the speech service; and
  `MediaCapture` recording 16 kHz mono PCM to a stream (`65140ce`). Checked
  in the isolated session with Piper speech as the fixture microphone: the
  Coach pane listens, the AugLoop and speech sockets connect, about 200
  audio messages stream, the speech socket closes normally, and
  `Rehearsal.SessionMetrics` reports the session. **Still open:** the
  Rehearsal Report stays on "Loading Your Rehearsal Report…" and the
  metrics show `AuthError InvalidToken3`. Coach asks for
  `service::ssl.live.com::MBI_SSL_SHORT` as an application with no tokens
  of its own; `6d7a4c3` redeems it through Office's personal account
  client. That fix is untested: this isolated copy's tokens are kept for the
  validation prefix, so every token lookup here misses whatever the client.
  The next check needs a session whose prefix holds the tokens.
  `tests/winrt-websocket.c` (with `tests/websocket-echo.py`, and wss://) and
  `tests/winrt-mediacapture.c` pass; Wine's compobj, marshal, wintypes and
  windows.media tests match the 0.1.35 runner. WebView2 pages can be
  inspected with the `AdditionalBrowserArguments` policy value `*` set to
  `--remote-debugging-port=N` (HKLM or HKCU
  `Software\Policies\Microsoft\Edge\WebView2`); the environment variable
  does not reach Office's WebView2.
- **Cameras broke with PipeWire 1.6.12** (`822134b`): it lists sizes as a
  default and a range (`width={ 320, [1, max] }`), which the camera code did
  not read, so the camera had no modes and PowerPoint said it was in use.
  The 0.1.35 runner fails this way on PipeWire's test camera; real webcams
  through PipeWire may too.
- **Sign-in prompt kept the code only until OK** (user report): the
  device-code message box hid the code before the browser opened and
  polling started. A sign-in window now stays up for the whole sign-in with
  the address, the code (large, selectable, copied to the clipboard), Copy
  code / Open browser / Cancel, and a status line; the browser opens at once
  (on `verification_uri_complete` when sent) and the window closes when the
  sign-in ends. Checked in the isolated session on the personal-account
  path: window shown over Office's dialog, clipboard holds the code (read
  back from another Wine process), Cancel closes it and Office's dialog. Not
  yet seen through a completed sign-in (needs a person to approve).
- **Word closed itself opening a document from OneDrive** (personal
  OneDrive; the downloaded copy opened fine). After the download Word read
  the document through Office's cloud cache (Csi) and found its stream
  gone: IStream::Stat on a Csi stream with no inner stream, Office's
  fail-fast tag 0x1d7815cf, exit code 494409167, no crash dialog. Found with
  gdb on the reproduced open (the user signed the isolated session in with a
  device code): a hardware watchpoint showed the stream being torn down by
  Csi's ILockBytes::Flush, called from Wine's ole32. Word probes every
  document with StgOpenStorageOnILockBytes; for a .docx that fails, and
  destroying the half-built storage flushed the caller's lock bytes. A
  storage that failed to open no longer flushes (`abbbfa0`); OneDrive
  documents open with AutoSave on. `tests/stg-probe-flush.c` fails on 0.1.33
  and passes; ole32 storage32 conformance tests 19036/0 failures before and
  after. On the way: GetFileInformationByHandleEx(FileStorageInfo) is now
  implemented (`b5c4f2f`, `tests/file-storage-info.c`); it was not the cause.
  Office remembers a document that crashed it and asks before opening it
  again ("caused a serious error"); answer Yes.
- **Released as 0.1.33** (`01e8b8e`, packages and checked SHA256SUMS in
  `dist/0.1.33/`): the thumbnail scrolling and cloud font fixes below. The
  container-built runner passes the Office suite (Word 11, Excel 17,
  PowerPoint 8 checks); thumbnail pane at 240 Hz: 285-326 draws for 90
  steps, input-to-draw median 4 ms (p90 6-7). Word wheel scrolling (Web
  Layout, ten alternating runs each against 0.1.32 with the per-property
  trace off): same draw counts, p90 12-25 vs 28-67 ms in the last five;
  both have occasional 150-290 ms stalls where Word redraws ~2000 line
  surfaces at once (its background work, not the compositor: per-frame
  setup and draw times are the same). Word used ~13% more CPU over the
  scroll on 0.1.33 (5.4 vs 4.8 s, three runs each), not explained yet.
- **Scrolling PowerPoint's slide thumbnails lagged** (240 Hz, 60-slide
  deck, 90 wheel steps over the pane; 0.1.32 -> now, three runs each):
  102-165 -> 283-345 pane draws, input-to-draw median 6.5-11 -> 3-4 ms
  (p90 20-32 -> 7-9), compositor draw per frame 7.4-8.4 -> 0.7-0.9 ms,
  longest wheel message in PowerPoint 43-70 -> 7-10 ms. Two causes:
  - Each thumbnail is an effect brush, which windows.ui rendered again
    every frame (sources and graph into two new float targets, ~0.8 ms
    each) and did not model in the target snapshot, so every frame showing
    one was a full redraw. Effects are now snapshotted (graph, property
    values, source brushes) and their output kept, as BGRA, while that
    snapshot, the D2D device and the DPI match (`4e989f3`).
  - PowerPoint redraws the frame around each visible thumbnail as the pane
    scrolls (~300 226x135 surfaces per 90 steps), creating ~18 compatible
    render targets each. Every Wine d2d1 device context created its own
    seven input layouts and vertex shaders and pixel shader; DXVK parses
    and MD5-hashes the bytecode of each, which was 60% of the UI thread
    (RIP sampling). They are now created once per D2D device and shared
    (`245638d`); the UI thread went from 64% to 22% of a core.
  The thumbnails and slide are pixel-identical to 0.1.32; editing a slide
  still updates its thumbnail. windows.ui composition tests (246, the same
  two known failures) and the Office suite pass. d2d1's conformance tests
  show the same 4 failures (`d2d1.c:6749-6750`) on 0.1.32 and now; both
  runs stall later in the run (0.1.32 in `test_dc_target`), so not all of
  it ran. Remaining 60-100 ms gaps in the isolated session come with
  100 ms `Present` blocks during which no input arrives either: its KWin
  composites in software. `tests/input-latency.py` takes a view position
  (`4ae707f`).
- **"Installing Office fonts" came back after updates** (any launch more
  than an hour after the last attempt). Office downloads only cloud fonts
  it cannot find, and the Selawik stand-ins for Segoe UI's faces are Wine
  font replacements, which enumerate as those faces: Word never fetched
  Segoe UI, Semibold, Light or Bold, so the step never completed. The live
  prefix had Segoe UI Black, Symbol and Emoji only. Reproduced in the
  isolated prefix with the live prefix's font state (58 fonts, no Segoe UI
  faces); with the stand-ins dropped while Word primes the cache, 64 fonts
  including Segoe UI, Semibold, Light, Bold, Italic and Bold Italic, all
  registered, the substitutes removed. Retries now back off from an hour
  to a week, and the splash no longer says one time (`95e43d8`).

- **Released as 0.1.32** (`67ec2cd`, packages and checked SHA256SUMS in
  `dist/0.1.32/`): everything below down to the 0.1.31 release. The
  container-built runner passes the Office suite (Word 11, Excel 17,
  PowerPoint 8 checks), `region-span.py`, `gpu-child-edges.py` and
  `border-strip.py`; at 240 Hz Word's wheel-to-draw median is 3 ms (85
  draws for 90 steps) and key-to-draw 2 ms (p90 4).
- **Office animations capped at 95 frames a second on high refresh
  displays.** The live panel runs at 240 Hz. windows.ui ticks composition
  animations (Word's and Excel's smooth scrolling, caret fades,
  transitions) on the committing thread with SetTimer, which never waits
  less than 10 ms (USER_TIMER_MINIMUM); at 60 Hz a frame that started late
  also slipped by up to a frame. Waits under 10 ms now go to a frame clock
  thread that waits with a 100 ns timeout and posts a message to a
  message-only window of the arming thread (`001aa6f`). The isolated
  session's virtual output can run at 240 Hz (`kscreen-doctor
  output.Virtual-0.addCustomMode.2560.1600.240000.full`, then `mode.2`).
  `tests/input-latency.py`, 240 Hz, 0.1.31 compositor -> now:
  Word 90 wheel steps 49-68 -> 93-110 view draws, wheel-to-draw median
  4-5 -> 1-3 ms; Word typing key-to-draw median 8 (p90 12) -> 1-2 (p90 4)
  ms; Excel 115-120 -> 188-221 draws, median 9 -> 3-4 ms. 60 Hz is
  unchanged within noise. The Office suite passes and ran faster (Word
  11.5 -> 6.0 s, Excel 12.3 -> 7.4 s, PowerPoint 18.3 -> 12.4 s).
- **Callout beaks shown** (`d1b4fd2`, `765a4e0`): a composition target in a
  window with a complex region now renders offscreen and copies each frame
  (its damage) into the layer window's GDI surface, which keeps the region's
  shape; the frame is kept for WM_PAINT. That showed a win32u bug: a region
  span that starts and ends in one byte of the 1bpp shape mask set the bits
  after it, not its own (`l_mask & r_mask` for `l_mask & ~r_mask`), so the
  beak's tip pixel was hidden and seven beside it showed.
  `tests/region-span.py` fails on 0.1.31 and passes now. The region is read
  at most every 500 ms per target: reading it every frame for each of
  Word's ~40 targets cost ~1.5 ms a frame.
- Measured, not changed: Wine's input path adds under 10 ms (the wheel
  events' compositor timestamps, now traced, against their delivery).
  Word's UI thread makes ~19,000 server requests a second while scrolling
  (registry: Outlook security policy keys and `IniFileMapping\desktop.ini`
  for an `IShellItem2::GetPropertyStore` it retries ~16 times a second;
  `GetProp`; hook chains; clipboard polling), under 1% of a core each. The
  isolated KWin fell back to QPainter (`eglInitialize failed`), which holds
  client buffers: there, about 4% of the compositor's presents block
  4-68 ms in DXVK's image acquire (swap chains of one buffer allow one frame
  in flight). Not yet measured with GPU compositing.
- **White lines across Office windows at 125%** (reported in Publisher's
  dark theme, in all apps): a white row under the ribbon, a white column at
  the end of the horizontal scroll bar. KWin rounds a subsurface's position
  and its size to device pixels each on their own (not its edges), so a GPU
  child whose far edge depended on position + size landing there showed a
  pixel short and the window's unpainted (white) surface beneath. The size
  is now chosen from the device pixel the position lands on, for client
  surfaces and the overlays above them (`fa7c775`). Where no size reaches
  the edge (one in five at 125%) the child covers one device pixel more.
  `tests/gpu-child-edges.py` (25 D3D children, every position and size
  modulo 5, four window positions) fails on 0.1.31 (children 90x91 for
  90x92) and passes now. Word, Excel and PowerPoint dark-theme captures show
  no stray lines; the thin lines left are Office's own outlines (formula
  bar box, ribbon group separators, notes divider).
- **The ribbon's shadow drawn over dialogs and callouts**: Office draws the
  shadow below its ribbon with an 8-pixel layered child window, which has a
  subsurface of its own. Restacking skipped such children, so it stayed on
  top, where Wayland creates subsurfaces, above the window's popups (also
  subsurfaces of the toplevel): Publisher's "Publisher is retiring" callout
  had a dark band across it. These children now take their place in the
  painting order (`b3e2f19`). The Office suite and `border-strip.py` pass.
- Checked, not bugs: the callout's 1-pixel white rim is Office's own
  content (it stays white with the target cleared to magenta). The grey
  (#7A7A7A) 1-pixel frame around Office's main windows is drawn by Office
  in its non-client area; it is no system colour of the prefix, which
  reports Windows 10 (build 19045), where Office draws its own frame. On
  Windows 11 DWM draws a darker border with rounded corners instead.
- Harness: a D3D11 back buffer that was only cleared is presented black or
  stale under DXVK (the clear is deferred; a readback runs it), so
  `tests/child-surface.c`'s loop frames never reach the screen and it
  checks only the first frame. Office draws before presenting and is not
  affected.
- **Released as 0.1.31** (`45cb9ea`, packages and checked SHA256SUMS in
  `dist/0.1.31/`): everything below down to the 0.1.30 release. The
  container-built runner passes the Office suite (Word 11, Excel 17,
  PowerPoint 8 checks) and `tests/border-strip.py`, idles Excel at 5 ms/s,
  ships the patched DXVK; the Arch and Ubuntu 24.04 package installs pass.
- **Idle Excel used 11% of a core** (about 110 ms of CPU a second, all on
  the composition thread): Office's text carets fade in and out forever
  (1.06 s key-frame animations), also while nothing is edited and the caret
  is hidden, and every animation tick snapshotted all of the compositor's
  targets to find nothing had changed. A tick now draws only when an
  animated value changed on a visual the last complete render pass reached
  (not under a hidden or transparent visual), and only the targets those
  visuals are in; while every animation holds its value the timer sleeps
  until the next change (`076c60c`). Idle, 10 s windows: Excel 111 -> 5
  ms/s; Word while its caret blinks 116 -> 96 (animation frames draw 1
  target instead of 12), Word after blinking stops 20 on both; Publisher,
  Access, OneNote, PowerPoint 0-1. The caret blinks at the same rate, the
  cell cursor glides with the same 5-8 frames a move, `windows.ui`
  composition tests (246, the same two known failures) and the Office suite
  (Word 11, Excel 17, PowerPoint 8 checks) pass as on 0.1.30.
- **A blinking caret in Word cost 2-3.7 ms a frame to draw** for a 5x30
  pixel damage: Office's caret and selection surfaces are virtual surfaces
  262144 pixels square, and every frame drew each valid rectangle of each of
  their tiles (one surface took 2 ms). Tiles outside the target or the
  damage are skipped now (`d415eb8`): caret frames draw in 0.4-0.8 ms.
  Every Vulkan present also restacked its toplevel (window list, child
  rectangles, overlay copies) and committed it; now only a new or moved GPU
  child does (`201b10e`): DXVK's submit thread 26 -> 12.5 ms/s. Word with a
  blinking caret: 116 ms/s on 0.1.30, 57-75 now. Checked: caret blink,
  Word selection and scrolling, PowerPoint typing and selection,
  maximize/restore, ribbon collapse, Office suite, composition tests.
- **Scrolling in Word took over two cores** (80 wheel steps over a 1000
  paragraph document: 11.75-12.3 CPU seconds on 0.1.30). The composition
  thread spent 43% of its time in DXVK copying whole context states: Wine's
  D2D swaps the context state twice per draw, and DXVK copied every binding
  slot of six stages (256 class instances, 128 views ... each). The DXVK
  build now copies only bound slots (`runner/patches/dxvk-context-state-copy.patch`,
  `067c5c1`): 27%. With the changes above, 10.6-10.7 CPU seconds. Most of
  the rest is Word itself: 20 steps update 347 surfaces 2470 times (12
  megapixels, mostly word-sized rectangles redrawn on each step), probably
  re-rendering text at each new fractional pixel offset at 125%; not
  compared with Windows. Replacing DXVK's spinning device lock with a
  spin-then-wait lock made no measurable difference and was dropped.
- Open: expressions are parsed from their text at every evaluation; the
  composition snapshot of an unchanged target still costs 0.15-0.2 ms.
- Intermittent, also on 0.1.30: Word's Navigation pane header drew as
  vertical stripes in 1 of 6 launches on 0.1.30 (0 of 6 with the changes
  above; too rare to call fixed). Once, right after restoring Word, a
  second status bar showed below the window; it did not happen again in
  five more restores.
- **Office dialogs had no shadow:** Office draws each dialog's four
  `MSO_BORDEREFFECT` shadow strips once with UpdateLayeredWindow, then shows
  them. Showing a strip makes its surface a subsurface of the dialog, and
  clearing the surface's old role attached a null buffer, so the strip stayed
  empty: the dialog sat flat on the sheet. A layered window's last pixels are
  now attached again when it gets a new host (`e0229fc`). The PivotTable
  dialog now fades 255 to 184 to its accent border on the left and 166 to
  255 on the right (device pixels); context menus also have their shadow.
  `tests/border-strip.py` fails on 0.1.30 and passes now; the floating-strip
  check still passes.
- **Excel's chart flyouts cut the top half off their headings** ("Style /
  Color" of Chart Styles, "Chart Elements"): their window region has a beak,
  which splits it into one band per scanline, and GPU children were cropped to
  the largest single rectangle of the region data, the body below the beak.
  They are now cropped to the largest rectangle inside the region (`0d05347`).
- Checked on 0.1.30 and fine: Word comments (the Comments pane header no
  longer shows stripes; card, reply box, anchor highlight, margin icon), the
  account flyout, title-bar search; Excel quick chart, chart Filters flyout,
  Format Cells (Number, Font, Border, Fill), PivotTable dialog, context menu
  and mini toolbar, ribbon tooltips. The yellow account warning in the test
  prefix comes from its in-memory keyring losing the tokens when the test
  session restarted, not from TuxOffice.
- Harness note: screenshots are in logical pixels, so one-pixel borders at
  1.25 blur or vanish; `ScreenShot2` with `native-resolution` captures device
  pixels. Display coordinates of a 2000-wide preview times 1.28 are input
  coordinates.

- **No frame around the selected slide thumbnail (reported on 0.1.25):**
  PowerPoint draws the selection and hover frames as a group of two rounded
  rectangles filled in alternate mode (a 5 px ring). d2d1's geometry groups
  had no fill or outline at all, so nothing was drawn; they now build one
  from their sources (flattened, in the group's fill mode). Rounded
  rectangle Simplify also centred its corner arcs as if y pointed up, so each
  corner bulged outside the rectangle; the stroker uses Simplify, so rounded
  rectangle outlines everywhere had those corners (PowerPoint's combo boxes
  now show proper rounded outlines too) (`0735122`). Thumbnails: selected
  (dark orange-red), hover (light orange), selected without the pointer
  (darker red), with rounded corners.
- Checked and not a bug: Insert > Table is a split button in this Office
  build; the icon inserts a default table and the arrow opens the grid.
- **Status bar text clipped in Publisher ("Page: 1 of") and Outlook ("last
  updated on 11/24/202"):** DirectWrite's "Segoe UI" family held only the
  Semilight face Office ships, so NetUI measured labels narrower than GDI
  (Selawik substitute) drew them. dwrite now fills a family's missing faces
  from its Wine\Fonts\Replacements entry (`9abef03`, 0.1.30).
- **Segoe UI, Calibri, Aptos and Office's other fonts were not installed
  unless `tuxoffice fonts cloud` was run by hand (reported on 0.1.29):**
  the first launch after signing in now has Office fetch them from
  Microsoft's cloud font service and registers them prefix-wide (59-61
  fonts, about 30 s, shown in the launch window), retrying hourly until
  Segoe UI Semibold, which the service sends on a later request, is there.
  The service has no Segoe UI Bold or italics; only those faces still map
  to Selawik's. Setup offers Windows' Segoe UI Variable and icon fonts when
  run in a terminal (their licence must be accepted) (`01776e7`). Publisher's
  status bar and ribbon checked with the real Segoe UI.
- **Word's Design-tab style gallery took seconds to fill the first time:**
  every GDI font instance, and each CJK fallback face linked to it, queried
  its file's attributes and reopened the file through a case-insensitive
  path lookup; only 10 released fonts were kept. Faces now remember their
  file's time and size, mappings are found by path first, 64 released fonts
  are kept, and the fonts directory is spelt as on disk (`fdef1d6`). Main
  thread file system calls on the fill fell by about 3/4, CPU 3.6-3.9 s to
  3.4-3.5 s, the gallery reacts about 120 ms sooner; GDI text is
  pixel-identical. The rest of the fill is spread out: FreeType hinting
  (~19% of the main thread), Office's code (~20%), and some 72,000
  wineserver round trips in 6 s, 45,000 of them registry calls (Office's
  policy keys, a CoCreateInstance of MLang 182 times, a failing WinRT
  ProtectionPolicyManager activation 109 times, desktop.ini lookups for
  each folder of the QuickStyles path). A client-side registry cache would
  be the general fix; not started.
- Word's right-click mini toolbar stays fully transparent (only its shadow
  shows) until the pointer moves, then appears 270 ms later. Traced: NetUI
  starts the toolbar's appear animation (opacity 0 until 96% of 277 ms,
  then 1) only on a mouse move with a new position; a synthetic move at the
  same position, as Windows sends when windows are shown, was tried in
  wineserver and ignored by Office, so it was not kept. Whether Windows shows
  it without any movement is unverified; real mice nearly always move a
  little. PowerPoint's Design tab themes, Excel's Conditional Formatting menu
  (hover, submenus, ScreenTips) and the context menu itself render correctly.
- Sweep notes (0.1.29-0.1.30): Word, Excel, PowerPoint, Publisher, Access,
  OneNote ribbons all render. Backstage template thumbnails fill within
  2 s (not blank; the earlier capture was too early). Word, Excel and
  PowerPoint Font, Find/Replace, Paragraph, Format Cells and Insert Function
  dialogs render correctly at 1.25 scale. Access datasheets draw very faint
  lines (3-11 levels off white) right of the last column; unverified
  against Windows. Object-model suites unchanged: Access 42/44 (the known
  XML export and compact), ADO 7/7, Publisher 143/143, formats 50/50, media
  13/13, VBA 5/5, OneNote 9/10 (FindPages needs Windows Search). Perf note:
  Word idle with a blinking caret is ~125 ms/s CPU (UI thread 65, DXVK 45).
- **Excel's cell cursor jumped instead of gliding, and animations felt
  choppy in every app (reported on 0.1.28):** Excel decides at startup
  whether to animate from SPI_GETANIMATION's iMinAnimate ("Animate windows
  when minimizing and maximizing", on by default on Windows). Wine always
  reported 0, so Excel told AirSpace to disable its process animations and
  every cell move, in-cell and grid animation was instant. MinAnimate is now
  a real setting with the Windows default of 1 (`e1a2c9f`). Found by
  following AirSpace (Mso40UI) from the zero animation durations back to
  its process animation-disable count and to Excel's call that set it.
  Separately, composition animations in all apps ran at an uneven 40
  frames a second: frames were drawn only in Office's commits, which come
  some 11 ms after CommitNeeded and no sooner than a frame apart. The
  animation clock now draws frames itself at the display rate when the
  application has nothing uncommitted, as DWM does, and a visual that only
  moved redraws where it was and where it goes instead of the whole
  window (`60461fb`). Word's End-key caret glide: 7 frames 17-18 ms apart
  instead of 4-5 full redraws 20-25 ms apart; Excel's cursor glides over
  about 100 ms.
- **The Shapes gallery's More button had a shaded left half (reported on
  0.1.27):** a light sheen in dark mode, grey in light mode. Office draws the
  button as a nine-slice image: one 7x11 bitmap, DrawBitmap with a source
  rectangle per slice, the middle a one pixel column stretched 24 times.
  Wine's DrawBitmap clamped sampling to the whole bitmap, so linear filtering
  blended the border column into half of the stretched middle. Sampling now
  stays inside the source rectangle (`71bbafa`, tests/d2d-source-rect.c).
  Office issues about 47,000 such draws per start, so other nine-slice
  outlines may look crisper too; the ribbon was otherwise pixel-identical.
- **Office dialogs (NUIDialog) showed a white strip instead of their caption:**
  Office paints the dialog caption, buttons and accent border itself, but the
  dialog's client area is a DXVK swapchain, and on every present winewayland
  decided the window had no contents and committed a transparent dummy buffer
  over it, so the slide behind showed through the frame. The check compared
  the window size with the content size, which is recorded in device pixels
  and is one pixel smaller when the window size has no exact scale (592 px at
  1.25 shows 591) (`81fb675`). The caption now shows with ? and x, and x
  closes the dialog. The same check affects every window with a GPU client
  area and an inexact size.
- Wine's own Windows 11 style caption buttons were zero-sized in per-monitor
  DPI aware programs (the close glyph drew as a dot, and the buttons could
  not be hit); they now scale with the system DPI (`d3c0682`).
- Open (seen while verifying 0.1.27, also in 0.1.26): the header of Word's
  Comments pane draws as vertical stripes where its title and buttons should
  be.
- Not pursued: a scripted click on a Shapes gallery item right after the
  pointer jumps onto it from the ribbon and rests 0.5-1.5 s is ignored on the
  first use; moving across a neighbouring item first works.

- **PowerPoint text boxes showed nothing while typing (reported on 0.1.24,
  present since at least 0.1.5):** from the click into a placeholder, every
  composition frame of the slide view failed, so the slide never updated
  (typing, selection handles, even resizing the window) until another slide
  was shown. PowerPoint draws its caret and text selection as a
  262144x262144 virtual surface in DestinationInvert mode; the inverted-brush
  path computed width x height in 32 bits, which overflowed to 0, tried a
  262144x262144 offscreen target and failed, and a failing visual discarded
  the whole frame. Fixed in layers:
  - a frame is presented even if one visual fails to draw (`39df254`);
  - DestinationInvert is drawn with a destination blend,
    src x (1 - dst) + dst x (1 - src), for any brush and size; the old
    approximation (invert the brush's own colours) turned the grey selection
    into an opaque block (`806349f`);
  - d2d1 applied no primitive blend at all (MIN, ADD, MAX, COPY were stored
    and ignored); it now uses a blend state per mode, plus a private one for
    the invert above (`f012a67`);
  - PowerPoint's selection highlight is a command list that clears to the
    highlight colour; replayed onto the target its Clear erased the selected
    text. Lists containing a Clear are replayed in a layer, as an image is
    composited on Windows (`f012a67`).
  Checked: typing in title, subtitle and bullet placeholders shows at once with
  a blinking caret; Ctrl+A shows a grey highlight with the text; bold, undo,
  new slide, slide thumbnails, the Insert and Home ribbons, drawing shapes.
- **First click on an Insert > Shapes gallery item did nothing** in a fresh
  PowerPoint. `IsWinEventHookInstalled` was a stub returning TRUE, so Office
  did accessibility work on every event as if a screen reader listened; it
  now asks win32u whether a WinEvent hook exists (`2d5b372`). Open: in a
  scripted run the click is still ignored if the pointer jumps from the
  Shapes button straight onto the item and rests there 0.5-1.5 s; moving
  across a neighbouring item first, as a hand does, works.
- **Excel sheet tabs were a plain grey rectangle (reported on 0.1.24, present
  since at least 0.1.10):** Excel draws the tab strip's background, suspends,
  then begins an update for each tab, the next-sheet arrow and the new-sheet
  button on the same virtual surface; its render thread ends them all with
  one EndDraw. BeginDraw refused every update after the first. A surface now
  queues unfinished updates (own device context, own bitmap when virtual) and
  completes them all at EndDraw (`c421ff5`). Both themes now show Sheet1,
  Sheet2 with the active tab underlined, the arrows and +.
- **PowerPoint feature pass (0.1.25 runner):** working: typing in title,
  subtitle, bullets, table cells and notes; Ctrl+A, bold, undo; new slide;
  thumbnails; Design themes (and the Designer pane's online ideas);
  Transitions (Fade applies, slide marked); slide show (F5, arrows, Esc);
  Insert > Table, shapes from the Home gallery; right-click menu and mini
  toolbar; Ctrl+S, close and reopen (table, cell text, notes kept).
  Open: Office dialogs (NUIDialog, e.g. Font from the context menu) show a
  blank white strip instead of their caption once their content renders
  (on 0.1.24 the caption showed but the content stayed blank). Office handles
  WM_NCPAINT itself; drawing the default frame after it (tried and reverted)
  did not show, so something white is composited over the frame. Also seen
  once: the Insert > Table button inserted a 2x4 table without the grid.
- Released as 0.1.25: suites, the WebView2 test and the Arch and Ubuntu
  package installs pass; Excel tabs and PowerPoint typing checked on the
  container-built runner.
- Harness note: in the isolated session screenshots from `ScreenArea` are in
  logical pixels (2048x1280 of a 2560x1600 capture) and so are eis-input
  coordinates; an earlier x1.6 conversion made clicks land on neighbouring
  controls and looked like PowerPoint bugs.

- **Word text stayed blurry after scrolling (reported on 0.1.23):** at 172%
  a page, or both pages around a page break, kept a soft grey copy of the
  text, or a doubled one, with no input for as long as the window stayed.
  On Windows, Word shows a placeholder only while a page's tiles are late
  (white plus a page image a tenth of the size, stretched, both at 30%
  opacity) and the sharp tiles replace it a frame or two later. Word builds
  the stacking order by inserting each page's placeholder at the top of the
  pages container and then inserting the same visual again below the
  page's content; it does the same with its caret and marker visuals (53
  re-inserts into the same collection and 20 into another one in one
  scroll). A Windows visual has one parent, so the second insert moves it.
  Wine's `VisualCollection` added a second entry and left the first, so the
  placeholder kept drawing over the text. Inserting a visual that is
  already in a collection now moves it, and `Visual.Parent` returns the
  container (it was always null). The `uitree` debug channel traces
  inserts, removals, visibility, opacity and animations. Checked at 172%
  with touchpad and wheel scrolls ending on page breaks: sharp 0.3 s after
  each scroll; the caret still blinks; Word, Excel and PowerPoint suites
  and the WebView2 Online Pictures test pass.
  Released as 0.1.24: the container-built runner gives the same sharp
  results and passes the suites; packages install on Arch Linux and Ubuntu.

- **Launch window (25 November):** `tuxoffice run` showed nothing until
  Office's own splash, which after a cold start took 4.5 s in the test
  session, 13.9 s right after a runner update (`wineboot -u`), and minutes
  while .NET or WebView2 install. The launcher now starts
  `tuxoffice-splash` (`lib/splash.c`, built into the runner) first: a native
  Wayland window (xdg-shell, fractional scaling; X11 through libX11 when
  there is no Wayland display) with the TuxOffice logo, the app's name, a
  status line and a bar in the app's brand colour. Slow steps report to it:
  "Applying the TuxOffice update…", "Installing .NET Framework 4.8…",
  "Downloading Microsoft Edge WebView2…" with curl's percentage, "Importing
  trusted certificates…". Before `exec wine` the bar follows the time the
  last launches of that app took (`profiles/APP.launch`); without a
  measurement it sweeps back and forth. win32u removes the file named by
  `TUXOFFICE_SPLASH_READY` when the process first shows a toplevel of at
  least 100x50, which closes the window 0.35 s later; it also closes when
  Office's process (the launcher's, after `exec`) exits, as a second
  instance does after handing its files to the running one, and after 120 s.
  Launch errors (`die`) stay in it, in red, until clicked or for 30 s. It
  uses the launch's `XDG_ACTIVATION_TOKEN`, so the desktop's launch feedback
  ends when it appears. First frame 60–140 ms after it starts. Checked in the
  isolated session: cold Word, Word again while running, Excel opening a
  workbook, error, dark theme, X11 under rootful Xwayland; focus goes to
  Office's window each time. Word, Excel and PowerPoint suites pass.
  `TUXOFFICE_SPLASH=0` turns it off. `fetch` now also returns curl's
  failure instead of continuing without the file.
  Released as 0.1.23: the container-built runner passes the same launch
  timelines (Word, PowerPoint) and the Word, Excel and PowerPoint suites, and
  the packages install on Arch Linux and Ubuntu 24.04.

- **Publisher took the focus back whenever it lost it (reported on 0.1.21):**
  with a picture or shape selected, switching to any other application made
  Publisher show "You can only type into a text box, table, and certain
  shapes" and activate that message, again on every switch. The Wayland
  text-input leave handler always posted an empty IME composition update,
  which win32u delivers as a `VK_PROCESSKEY` key press to the focused window.
  It now clears a composition only when one is in progress. Not specific
  to WebView2; reproduced after inserting a Bing picture, 0 message boxes
  with the fix.
- **No cursor over web views (reported on 0.1.21):** the server sends the
  cursor change for a window under the pointer to the toplevel that
  receives the pointer events (Office's), with the browser's cursor handle,
  which Office's process cannot read, so the cursor was hidden. A process
  that sets the cursor over its own window inside another process's
  toplevel, or over a non-activating popup, now has winewayland pass the
  matching cursor shape (wp_cursor_shape) to the owner's process, and the
  owner ignores cursor handles it cannot read. Traced: I-beam over page
  text, arrow elsewhere, Office's own cursor over its own area.

- **WebView2 renders under native Wayland (25 November):** Office's web
  dialogs were blank because WebView2's browser draws into a child window
  of Office's dialog from another process, and winewayland has no way to
  draw into a toplevel owned by another process: win32u gave such DCs no
  surface and the pixels were dropped. For drivers without a `GetDC` entry
  point, the drawing process now paints into a section shared with the
  toplevel's process (flushed when the DC is released, since Chromium's
  processes never go idle) and posts an internal message to the window's
  parent; that process copies the damaged area into its own window surface
  through a DC of the child, so it is clipped like any child (`64353f5`).
  WebView2 starts with `--disable-gpu --disable-direct-composition`
  (`0d2b6b8`): its GPU frames go through DirectComposition, which still
  cannot reach the host's window, while software frames are GDI drawing.
  `tests/cross-process-child.c` fails on 0.1.19 (white) and passes three
  bands and 19-20 of 20 animation frames with the fix.
- **Results:** PowerPoint Online Pictures searches Bing and inserts the
  picture with its attribution (Designer then offers layouts); Word Stock
  Images inserts a picture; Publisher's Insert Pictures dialog renders,
  Browse opens the KDE chooser, and Bing search inserts a picture. Typing,
  clicks and repaints reach the page.
- **Popups of the browser process (`633d688`, `8d541bd`):** WebView2's
  tooltips, `<select>` dropdowns and Office's Help pane are popups of the
  browser process, owned by (or, for the Help pane, placed over) an Office
  window. winewayland made them xdg_toplevels: KWin focused them, so the
  dialog took the focus back and typing went nowhere (first worked around
  in `1ea4d2e` by leaving tooltips unmapped), dropdowns were invisible and
  the Help pane was a separate window somewhere on the desktop. The popup's
  process now copies its pixels into a section shared with the owner's
  process, which shows them in a desynchronized subsurface above its own
  popups; pointer input on it maps back to the popup. WebView2's fallback
  for visual hosting is an unowned, non-activating tool window; its host is
  the window under it of the process that started the browser. Drawing by
  Chromium's GPU process into a browser-process toplevel is shared as well.
  Checked: a `<select>` opens in place, fades in to opaque, and real
  compositor clicks choose an option; PowerPoint's Help pane renders inside
  its pane; Publisher's Bing search still takes typing after hovering.
- **Publisher picture download:** Publisher downloads the chosen picture
  with `HlinkParseDisplayName` + `HlinkResolveMonikerForData`. Office
  patches `MkParseDisplayNameEx` (urlmon) and `MkParseDisplayName` (ole32)
  with inline jumps, and the hooks fail for these URLs, so Wine's hlink fell
  back to a file moniker, bound nothing, and Publisher offered to "Convert"
  an empty file. hlink now creates URL monikers for http/https/ftp itself
  (`7098a45`); the download then completes (1 MB JPEG) and inserts.
- **WebView2 runtime in setup:** `tuxoffice setup` installs Microsoft's
  evergreen standalone runtime (about 300 MB), and existing prefixes get it
  once on their next start; failure only warns (`a513ee0`). Tested in a
  fresh empty prefix: 2 min 20 s, then a web view renders there too.
- **Regression on the candidate:** office-suite Word 11, Excel 17,
  PowerPoint 8 checks pass; functional formats and vba pass.
  `embedded-chart-ui.py` fails ("Full Excel document window did not
  appear") on both the candidate and the 0.1.19 release runner, so it is
  not caused by these changes.
- **Still open here:** icon glyphs on the Bing pages show as boxes: the
  page's `FabricMDL2Icons` web font returns 404 from Microsoft's CDN, and
  Windows falls back to its Segoe MDL2/Fluent icon fonts, which come from
  the optional `tuxoffice fonts segoe`. The Online Pictures heading asks for
  a family named "Segoe Semibold" and gets the default serif face; whether
  Windows matches that name is unverified. The Office Add-ins store dialog
  is hosted in the IE WebBrowser control (Wine Gecko), not WebView2, and
  stays on its loading spinner.
- **0.1.21** (`35288d5`, packages and checked SHA256SUMS in `dist/0.1.21/`)
  has all of the above. Its runner passes `tests/cross-process-child.c`,
  `tests/webview2-office.py` (Online Pictures renders, takes typing, shows
  results and inserts; 0.1.19 fails the rendering checks) and the
  Word/Excel/PowerPoint suite; `packaging/test-packages.sh` passes on
  archlinux:latest and ubuntu:24.04. Also checked by hand: Excel's Icons
  picker inserts an SVG icon. Host pacman is still **0.1.13-1**.
- **0.1.20** (`45f8a3f`, packages in `dist/0.1.20/`) contains the rendering,
  focus workaround, hlink and setup changes but not the popup compositing,
  which came after it. Its runner passes the cross-process test, renders
  the probe page and passes the Word/Excel/PowerPoint suite.

- **0.1.19 built and installation-tested:** final binary source is `78d6ae5`.
  All four formats and verified SHA256SUMS are in `dist/0.1.19/`. Clean Arch
  system installation, 32/64-bit execution, removal and per-user installation
  pass. An existing isolated 0.1.18 prefix upgrades through the launcher without
  a manual `wineboot`, then passes the 120-type metadata and lifetime regressions
  on both architectures. The release runner passes the 8,114 metadata, 118 index,
  180 dual-view, 140 interface and 82 stream checks per architecture, plus all four
  provider/session lifetime cases. Native Access Labels passes one complete
  round, native Publisher picture-file insertion passes six assertions with two
  KDE file dialogs and PDF pixel verification, and Excel-to-Word VBA passes five
  checks. The metadata candidate additionally passes three rounds/64 assertions
  of the broader Access Create/edit/reopen UI test. Publisher's Pictures source
  gallery, Access XML export/compaction, broader Outlook coverage and Windows
  performance parity remain unfinished. Host pacman remains **0.1.13-1**.
- **ADO recordset connection leak fixed:** destroying a recordset previously
  discarded its retained `ActiveConnection` pointer without releasing it, leaving
  the provider and session alive. Final release now releases that connection
  after closing the rowset. The lifetime regression reproduces the leak on both
  architectures before the fix and passes afterwards; the existing ADO suite
  still passes 1,012 checks per architecture (39 TODOs and one ODBC skip).
  The fix is `78d6ae5` and is included in 0.1.19. It does not resolve Access's
  separate compaction failure: the object-model suite remains 42/44, and a
  minimal reproduction fails after merely reading `CurrentProject.Connection`,
  even though the wrapper is destroyed before the database closes.
- **Access Labels completes with the ADO type-index fixes:** native VBA's
  `GEN_PROJECT::TypeInfoFromCompressedTypeId` requests ADO 6.1 types at public
  indexes including 68, 70, 71, 72, 83 and 92. The previous 68-type library
  cannot satisfy these requests, so form type-information loading fails before
  the wizard can call `FillFields`. The new library supplies all 120 public
  entries, including deprecated interfaces, missing enums and construction
  interfaces, in the native index order. WIDL's optional `--typelib-order=file`
  preserves that ABI without changing its normal dependency traversal. The
  oleaut32 reader now honors the MSFT index table instead of assuming that
  descriptions occur in index order; internal references retain segment offsets.
  No Office callback or executable is replaced. The preceding callback
  investigation below is historical; the empty field list now has a demonstrated
  cause and fix. Source commits are `2ebe422`, `92a0c34` and `b3bbb26`.
- **Labels and COM regression coverage:** `tests/access-labels.py` passes three
  rounds and 28 object-model assertions, using the actual Create ribbon and
  wizard. Each round selects a field, creates and sorts a label report, exports
  through the native KDE save dialog, verifies all 25 PDF values in order, and
  saves and reopens the report in print preview. Test commit is `ccd0b66`.
  The new metadata probe passes 8,114 checks per architecture against the full
  public layout; the reordered-library regression passes 118 checks per
  architecture and fails ten checks per architecture against 0.1.18. Existing
  dual-view, ADO-interface and stream regressions pass 180, 140 and 82 checks
  per architecture. WIDL's ordering/input-validation test passes 32 checks.
  The full type-library suite executes 7,690/7,707 checks with no failing
  assertions; its 28 pre-existing successes inside TODO blocks still cause a
  nonzero suite result. Native Access's typed ADO test passes seven checks and
  Excel-to-Word VBA passes five. Access retains its 42/44 object-model baseline:
  XML export and compaction still fail. This is a Labels/metadata milestone,
  not full ADO, Publisher, Outlook or Windows performance parity.
- **0.1.18 built and installation-tested:** release source is `457f430`, with
  ADO changes in `8751807` and `84faa56`. All four formats and checked SHA256SUMS
  are in `dist/0.1.18/`. Clean Arch system installation, 32/64-bit Wine execution,
  removal and per-user installation pass. The packaged runner passes 140
  interface checks, 82 stream checks and the existing 1,012-check ADO suite on
  each architecture (39 existing TODOs and one ODBC skip). A separate prefix
  upgrade from 0.1.17 verifies that the launcher automatically registers 6.1 in
  both registry views and then passes all 222 new checks per architecture.
  Native Access's typed ADO test passes seven checks; Excel VBA's early-bound
  Word test passes five. The same-source candidate passes the three-round,
  64-check Access UI suite and retains Access's 42/44 object-model baseline,
  with only the existing XML export and compaction failures. The packaged runner
  also passes 24 Access UI checks and six Publisher inline checks with two
  native file dialogs, save/reopen and PDF pixel verification. These Publisher
  checks do not cover its still-broken Pictures source gallery. Host pacman remains
  **0.1.13-1**; no host installation or Office-prefix change was made.
- **ADO stream corruption and crash fixes:** partial text reads previously used
  an incorrect byte/character bound; the new 32-bit regression reproduces an
  unhandled page fault. Text writes also stored a trailing NUL instead of the
  Unicode byte-order mark, and seeking could truncate the stream. Reads now
  respect remaining characters, Unicode text preserves embedded NULs with the
  correct BSTR length, seeking preserves existing contents, overwrites preserve
  the suffix, and extending after truncation zeroes the newly exposed bytes.
  Binary writes accept nonzero SAFEARRAY lower bounds and both binary transfers
  copy the array in bulk. `tests/ado-stream.c` passes 82 checks per architecture;
  `tests/functional/ado.vbs` compiles and runs typed ADO 6.1 code inside native
  Access and passes seven checks. The preceding code returns 22 characters
  instead of 21 in that test. Five 4 MiB benchmark samples per architecture
  verify every byte: x64 median write/read times improve from 42.018/41.819 ms
  to 0.573/0.578 ms; x86 from 46.163/45.043 ms to 0.553/0.560 ms. Raw data,
  binary fingerprints and scope are in `bench/ado-stream-2026-11-24.json`;
  rerun with the stream probe's `--benchmark` argument. These are in-process API
  measurements, not Windows or whole-Office comparisons. The seek/overwrite
  behavior follows Microsoft's [Position](https://learn.microsoft.com/en-us/office/client-developer/access/desktop-database-reference/position-property-ado)
  and [WriteText](https://learn.microsoft.com/en-us/office/client-developer/access/desktop-database-reference/writetext-method-ado)
  contracts. Charset conversion, line operations and other existing stream
  stubs remain outside this fix.
- **ADO 6.1 reference and interface support:** native VBA tracing identifies the
  Labels size-query failure as a missing ADO 6.1 type library. Loading that
  reference throws `TYPE_E_CANTLOADLIBRARY` before expression lookup can reach
  VBA's `Mid` fallback. The runner now builds and registers a second, correctly
  identified ADO 6.1 type-library resource alongside 2.8 and accepts the matching
  interface IDs on its implemented objects. Both use the same existing vtables;
  the generated `ADO_LONGPTR` scalar is 64 bits on Win64 and 32 bits on Win32.
  `tests/ado-interfaces.c` passes 140 checks on each architecture, including
  modern/legacy object identity, actual recordset/command/stream calls,
  invocation through 6.1 type information and cross-apartment marshalling. The
  existing ADO suite passes 1,012 checks per architecture, with its 39 existing
  TODOs and one ODBC skip. In native Access, Labels now displays all 439 matching
  sizes and advances past the previous Null error. The later field list is
  still blank, including with the source table explicitly selected. Labels
  completion and full ADO feature coverage remain unverified. This change is
  included in 0.1.18; it has not been installed on the host.
- **Labels callback lookup narrowed down:** selecting the source table explicitly
  still leaves the field list blank. Native `BASIC_CLASS_GetIDsOfNames` tracing
  shows the actual wizard repeatedly failing to resolve `FillFields` with
  `0x800a09a1`. Separate Access callbacks work in both standard and form modules.
  The wizard's callback resolution and fallback are the next investigation
  target; the cause of the empty list remains unproven.
- **Faster Office type-library loading:** MSFT name references previously scanned
  the full linked list for every reference. A temporary sorted offset index now
  permits binary search while parsing, with the original scan retained if its
  allocation fails. The index is freed before returning the library. Across six
  samples per architecture/library, median x64 `LoadTypeLibEx` times change from
  70 to 4 ms (Access), 131 to 5 ms (Word), 182 to 6 ms (Excel), 27 to 2 ms
  (PowerPoint), and 17 to 3 ms (Outlook). The x86 samples also improve. Every run
  preserves type/function/variable counts and metadata fingerprints. Raw samples
  and measurement scope are in `bench/typelib-load-2026-11-24.json`; the reusable
  `tests/typelib-load.c` probe measures a caller-supplied library without
  registering it or creating Office objects. The existing type-library suite
  executes 7,690 x64 and 7,707 x86 checks on baseline and candidate with identical
  results: no failing assertions, 28 existing successes inside todo blocks, and
  15 remaining todos (one x64 resource-layout skip). This is a measured library
  parsing improvement; Windows and whole-Office performance parity remain
  unverified. This change is included in 0.1.17.
- **0.1.17 built and installation-tested:** release source is `72aa4a1`, with
  the type-library changes in `373db7d` and `a64912f`. All four package formats
  and verified SHA256SUMS are in `dist/0.1.17/`. Clean Arch system installation,
  32/64-bit execution, removal and per-user installation pass. The packaged
  runner passes the new 180-check regression on both architectures, 24 Access
  UI checks in one round, and six Publisher inline checks with two native file
  dialogs, save/reopen and PDF pixel verification. The preceding same-source
  candidate additionally passed the three-round 64-check Access and 12-check
  Publisher UI suites, the five-check Excel-to-Word VBA test, and Access's 42/44
  object-model baseline. The host remains on pacman's **0.1.13-1**; no host
  installation or Office-prefix change was made. Publisher's Pictures gallery,
  the rest of Labels, Access XML export/compaction, broader Outlook coverage and
  Windows performance parity remain unfinished.
- **Shared metadata for dual interfaces:** alternate `ITypeInfo` views previously
  received shallow copies of an editable description. Access obtains both views
  before adding its form-control getters; the original view then has no getters,
  causing `DISP_E_MEMBERNOTFOUND` during Labels form-class creation. Both views
  now share one editable description and reference count, with separate interface
  and type-compiler views preserving the appropriate dispatch signatures. The
  new `tests/typelib-dual.c` regression follows Access's creation order, checks
  metadata and binding, and invokes a property after releasing all original
  interfaces and the library. Both architectures pass 180 checks; the preceding
  runner fails 19 assertions per architecture. This includes marshalling both
  views into another COM apartment: their separate COM identities must preserve
  the different type kinds while their metadata and lifetime are shared. The full
  type-library suite runs 7,690 x64 and 7,707 x86 checks without failing assertions; eight formerly failing
  view-identity/reference-count assertions now pass on each architecture. The
  28 pre-existing successes inside unrelated todo blocks remain. The fix is in
  0.1.17; it has not been installed on the host.
- **Reverse name binding:** Access marks generated type information with
  `TYPEFLAG_FREVERSEBIND`, requesting base members to take precedence over child
  members. Wine ignored the flag, so fixing the shared metadata exposed field
  names such as `Name` ahead of built-in form and datasheet properties. Both
  `ITypeInfo::GetIDsOfNames` and `ITypeComp::Bind` now honor that order while
  retaining normal precedence when the flag is absent. The regression toggles
  the flag through both views, checks colliding and child-only members, and
  verifies missing names. Access's object-model suite returns to 42/44 checks,
  with only its existing XML export and compaction failures and no faults or
  timeout. The three-round Access UI suite passes 64 checks, Publisher's inline
  image workflow passes 12 checks with six native pickers and PDF pixel checks,
  and Excel VBA's early-bound Word test passes all five checks. Microsoft describes the flag's precedence in its
  [TYPEFLAGS documentation](https://learn.microsoft.com/en-us/dotnet/api/system.runtime.interopservices.comtypes.typeflags).
- **Labels now reaches its actual wizard:** native `TipCreateInstanceEx` returns
  success, and the Label Wizard form renders. Its next failure is "Invalid use of
  Null" when converting a label-list column to an integer. The size list contains
  one empty row, has column headings disabled, and exposes no recordset, despite
  439 matching Avery sizes. Explicitly requerying it reveals "Function is not
  available in expressions" for its nested `IIf`/`InStr`/`Mid` SQL expression.
  That exact query returns all 439 records through a separate DAO connection and
  populates a newly created Access list box. The manufacturer's simpler query
  also populates the wizard. The built-in wizard's expression-function lookup is
  the next investigation target; Labels is not working end to end. The earlier
  "Return without GoSub" message was VBA's HRESULT wrapper mapping `0x80020003`
  to `0x800a0003`, not an interpreter GoSub failure. Earlier source-line
  breakpoint tracing missed Wine's Invoke entry; machine-entry breakpoints
  established the actual missing metadata.
  Follow-up tracing finds VBA's `InStr` and `IIf` functions, but raw `Mid`
  binding returns no descriptor; `_B_var_Mid` resolves. The VBA compiler tries
  that private alias, while the failing wizard query does not. An ADO 6.1
  reference (`{B691E011-1797-432E-907A-4D8C69339129}`) also reports
  `IsBroken=False` but fails `FullPath` with `TYPE_E_LIBNOTREGISTERED`. Wine
  0.1.17 supplies the older ADO 2.8 type library. An initial temporary per-user
  path mapping did not clear the wizard failure and was removed. Subsequent
  tracing and a machine-level registration probe in the isolated prefix proved
  the missing reference was aborting expression lookup; see the newer ADO 6.1
  entry above. All temporary mappings were removed before implementing the
  correctly identified second library resource.
- **0.1.16 release built and verified:** packages and checked SHA256SUMS are in
  `dist/0.1.16/`. The portable runner was rebuilt from committed source in Ubuntu
  24.04. Clean Arch system installation, 32/64-bit execution, removal and per-user
  installation pass. Release verification passes the twelve 32-bit and six 64-bit
  path-conversion checks, ten native picker cancellations per architecture,
  three helper-failure fallbacks and Publisher's three-round inline picture test
  (12 assertions, six native pickers, saved/reopened images and PDF pixel checks).
  The 100-cancellation focus stress run was on the same-source candidate.
  Host pacman remains **0.1.13-1**; this release has not been installed there.
  The release includes the final picker focus fix, WoW64 path conversion with
  redirection, and rejection of an invalid explicit `TUXOFFICE_RUNNER` instead
  of silently selecting a different runner. Publisher's Pictures ribbon remains
  incomplete; these checks do not cover its WebView2 rendering/context defects.
- **Native picker selection coverage:** `tests/native-dialog-results.py` drives
  the real KDE picker through multiple-file Open and Save on both architectures.
  All four 0.1.16 release cases preserve paths with spaces, return every selected
  file and append the default `.docx` extension for a new save destination.
  The previous probe incorrectly cast its IFileDialog pointer to IFileOpenDialog;
  this called IFileDialog2's extra slots and crashed after a successful selection.
  It now queries the open interface explicitly. This was a test-fixture defect,
  distinct from Office's unresolved Pictures workflow.
- **32-bit native chooser path conversion:** the WoW64 entry for
  `wine_nt_to_unix_file_name` returned `STATUS_NOT_SUPPORTED`. As a result the
  32-bit common item dialog could not construct the portal helper's output
  path and silently opened Wine's fallback. The entry now widens the caller's
  object attributes and Unicode string before calling the existing conversion.
  Private Unix calls also bypass wow64.dll's redirection, so this path reuses
  Wine's existing redirector, including Sysnative and the thread's disable flag.
  `tests/native-path.c` checks Unicode file identity, short-buffer sizing,
  directory-relative names and a missing output file on both architectures.
  File identity checks cover System32, Sysnative, directory handles and disabled
  redirection. The baseline fails with `STATUS_NOT_SUPPORTED`; a first candidate
  also failed three redirection cases. The reviewed candidate passes all twelve
  32-bit checks, all six 64-bit checks and ten real 32-bit KDE cancellations.
  The focus driver accepts a `32` argument to preserve this coverage.
- **Native picker return race repaired:** tracing the intermittent failure
  showed `SetForegroundWindow` returning FALSE while the compositor's keyboard
  enter notification was still queued. Wine had deactivated the owner when
  input moved to the native portal; `SetFocus` then also failed because no
  window in the caller's queue was active. The modal return path now explicitly
  reactivates its owner before restoring the surviving edit control.
  The candidate passes 100 consecutive real KDE cancellations, and Publisher's
  three-round inline picture workflow still passes all 12 assertions and PDF
  pixel verification. This does not resolve the separate Pictures ribbon
  cancel/reopen context error, which still reproduces.
- **0.1.15 build:** packages are in `dist/0.1.15/`, with verified checksums.
  Clean Arch system installation, 32/64-bit Wine execution, removal and per-user
  installation pass. The desktop's pacman installation remains 0.1.13-1.
  The release's ADO fixture passes on both architectures. Extended native picker
  focus testing exposed a remaining intermittent race: 26 consecutive real
  cancellations passed, then the 27th returned NULL focus even though the edit
  was focused immediately before Show. A shorter release run also failed once.
  The initial focus restoration repair is therefore incomplete; this is still
  under investigation, and the test now supports longer runs and detailed logs.
- **Additional Access wizard failure reproduced:** Create → Labels fails in a
  fresh process with "The expression On Open ... Return without GoSub."
  The same 25-row fixture works with the ordinary form/report ribbon paths.
  This remains unresolved; successful form tests do not cover the VBA wizards.
- The functional runner now distinguishes an unhandled exception from Wine's
  "Unhandled token information class" diagnostic. The latter appeared during
  the Access audit without a process exception and must not be reported as one.
- **ADO provider cleanup:** normal connection creation now initializes the
  borrowed-provider ownership flag, and `Open` releases its temporary
  `IDBProperties` interface. The previous build reproducibly retained a provider
  reference after closing and sometimes skipped `Uninitialize` entirely.
  `tests/ado-lifetime.c` checks explicit Close, releasing an open connection,
  and failed initialization with a process-local provider fixture. All three
  cases return provider/session references to zero and balance initialization
  on both architectures. The existing ADO suite passes 1,012 checks on each
  architecture (39 existing todos, one unavailable ODBC-driver skip).
  Access's broader baseline remains 41/43 after this repair: XML export and
  compaction following its borrowed ADO connection still fail separately.
- **Access ribbon stress coverage:** `tests/access-ui.py` passes 64 checks over
  25 UI steps: three rounds each of single forms, multiple-item forms,
  datasheets and split forms, actual keyboard edits, persistence after reopening,
  and a ribbon-generated report with PDF text verification. Captured form views
  display their bound data, including both panes of the split form. Publisher's
  UI test now removes stale output files and requires every expected assertion:
  a COM error during VBScript argument evaluation must not silently skip a check.
- **Native chooser keyboard focus:** cancelling the real KDE picker left a
  caller's edit control unfocused; only its top-level window was activated.
  The common item dialog now saves the caller's focus and restores it after
  the picker returns, provided the control still exists within the owner.
  `tests/native-dialog-focus.py` reproduces the failure before the fix and
  passes three real picker cancellations afterwards. Helper-failure fallback
  checks and Publisher's three-round inline picture test still pass.
  This is an independently verified integration fix; the actual Pictures
  ribbon cancel/reopen error still occurs and requires further diagnosis.
- **Publisher picture-source loading:** fixed Web Services deserialization of
  a present, empty string element. `get_text()` treated `<Scope/>` as an absent
  field, so an optional `WS_WSZ_TYPE` became NULL. Microsoft's service catalog
  uses an empty Scope for its Exchange federation providers. Office rejected
  the catalog, left its cache unready, and repeatedly waited 30 seconds for a
  cache-change notification while displaying "Please wait while we load
  pictures." The full received catalog was valid (28 services); Office's
  partially parsed result stopped at the first empty Scope.
  Empty elements now provide empty text without consuming the closing node
  prematurely. Publisher reaches the actual Insert Pictures page at
  `insertmedia.bing.office.net/odc/insertmedia` with the candidate reader.
  Eight regression cases distinguish empty, absent and explicitly nil strings
  and check the following field. Both architectures pass 3,859 reader checks
  with no unexpected failures (51 existing todo assertions).
  This does **not** finish the Pictures repair: native Wayland still fails to
  display WebView2 content, and a cancel/reopen ribbon sequence exposed a
  separate Publisher selection/context error. WebView2 is currently installed
  only in the disposable test prefix, and setup still needs dependency handling.
- Publisher/Access/Outlook parity audit (24 November, in disposable prefixes):
  the actual Home → Pictures button hangs when WebView2 is absent, leaving
  Publisher disabled without a visible dialog. Installing the current runtime
  exposes a blank WebView2 dialog instead; the browser path remains under
  investigation. A direct picture-file command does reach the native chooser.
  Do not treat successful object-model picture insertion as coverage of this
  ribbon button.
- Fixed two independently reproduced native chooser defects. The portal now
  receives the owner's exported Wayland handle, so its modal chooser stays
  above Publisher when Publisher is activated again. Wine now waits for the
  helper process while dispatching window messages; if that helper exits
  without a result, it opens the Wine fallback instead of waiting forever for
  a file. Portal request creation has a 30-second limit; the user's response
  is still unlimited. All three helper-failure probes pass (successful exit
  without a result, failed exit, nonexistent executable). A direct Publisher
  picture insertion passed three rounds (12 assertions, six chooser dialogs),
  typing, cancellation, save/reopen and PDF pixel checks with the attached
  native chooser. `tests/publisher-ui.py OUTDIR 3 inline` reproduces this;
  its default ribbon mode preserves the unresolved Pictures-button regression.
  A standalone WebView2 probe also completes navigation successfully while
  displaying a blank window, so the presentation defect is not Publisher-only.
- Access's object-model baseline remains 41/43 (XML export and compaction
  after using its ADO connection fail). Outlook passed 28/28 local-profile
  checks with networking disabled. These are bounded regression checks,
  not full parity claims; no matched Windows performance baseline exists.
- Functional automation now requires its final RESULT marker and a successful
  process exit, preventing an early client failure from being reported as a
  passing run simply because no FAIL line was printed.
- Fixed the left-click spelling card fail-fast. The failing Office routine
  was `AirSpace::BackEnd::LayerWinComp::ApplyRoundedRectangleGeometryClip`.
  Wine now implements rounded rectangle geometry, composition paths and
  geometric clips, including their Direct2D masks. The speech COM activation
  error immediately before the crash was a separate issue.
- Restored the card's SVG icons and ellipsis menus. Office's
  `NetUI::React::SvgViewRenderer::GraphicCallback` serialized SVG into a shell
  memory stream, then abandoned rendering because `IStream::Commit` returned
  `E_NOTIMPL`. Memory streams now commit successfully; writes already update
  their backing buffer. Other stream implementations retain their behavior.
- Implemented WinRT DropShadow properties, sprite shadow attachment, masks,
  source policy and rendering. This fixes a second fail-fast in
  `AirSpace::BackEnd::LayerWinComp::InitializeDropShadow`, exposed by regular
  prefix validation. Five screen-pixel cases cover visible shadows, transparent
  masks, inherited alpha and a mask drawn on an application-owned device.
- Restored Office's border-effect surfaces, which Soda explicitly discarded.
  Child surfaces now use their actual root window rather than guessing it
  from a nearby screen point; a ribbon shadow no longer becomes a standalone
  desktop window. Setup enables the Windows drop-shadow preference through a
  bundled helper, preserving the other preference bits.
- Fixed a captured Wayland deadlock: window-region updates held Wine's user
  lock while waiting for a surface lock, while a surface flush and the
  Wayland driver waited on the opposite lock chain. Surface updates now
  retain a reference and run after releasing the window lock, including the
  outer caller's reference.
- Released the Direct2D render-target binding before saving its private D3D
  context state. Resize tests no longer report a retained swapchain backbuffer.
- Replaced stock DXVK installation with a locally compiled, matched bundle
  gated on the required Wine fixes. Setup falls back to built-in D3D when
  that bundle is unavailable. Setup also preserves real Segoe UI fonts and
  runs prefix registration after building the runner.
- Fixed Excel's Recommended Charts → Scatter fail-fast. Office expects
  `ID2D1DrawTransform::SetDrawInfo` while its node is added to the transform
  graph during effect initialization. Wine called it after initialization.
  The graph now initializes each node's rendering information immediately.
- Fixed a Vulkan present crash after a swapchain's window was destroyed:
  failed recreation no longer reuses freed semaphore arrays or a stale handle.
- Fixed signed cross-process DPI coordinate scaling in wineserver. Negative
  positions previously overflowed to coordinates around 35 million.
- Visual property setters now request composition commits. Missing requests
  left visual changes waiting for unrelated redraws. Matched desktop tests
  show a repeatable reduction in scrolling stalls after the initial update.
- Removed an unused full-window composition bitmap copy and skipped rendering
  targets whose parent window is invisible. These separate optimizations did
  not eliminate the measured scrolling stalls on their own.
- Fixed PowerPoint's shutdown assertion. When an object disconnected itself
  during a COM call, Wine released the final stub references on an RPC worker.
  Those releases now happen in the server apartment before completing the call.
  PowerPoint enforces main-thread ownership for those interface releases.
- GPU selection now runs before any Wine client starts background services,
  so COM-launched and embedded Office applications inherit the display GPU.
  A default, unforced COM Excel launch now selects Intel, and its independent
  calculation/readback checks pass.
- Protected complete Direct2D draw transactions on shared D3D devices and
  enabled multithread protection when composition shares an application's
  rendering device. The bundled DXVK also locks context-state swaps.
- Added a prefix-local PostScript layout fallback for installations with no
  default printer. It uses Wine's generic PPD and preserves an existing default.
  The runner bundles the helper; setup provisions it without host CUPS changes.
- Registered Office's chart proxy interfaces from its installed CHART.DLL
  NDR metadata. This fixes PowerPoint chart insertion and embedded worksheet
  access. The extractor validates the proxy tables without fixed binary
  offsets or executing Office's registration code. Setup and post-install
  apply the repair; it is also installed in the regular prefix.
- Removed tracked `wine/autom4te.cache` output and ignored that directory.

## 24 November, later: browser view, callouts, capture devices

Committed after 0.1.5; checked in the isolated session.

- **"View in a web browser" said "Invalid Handle" (Outlook).** Outlook saves the
  mail as a Single File Web Page (`.mht`) and shell-executes it; `mhtmlfile` had no
  open command, so Wine tried to run the file. `lib/webarchive.py` unpacks the archive
  into a private folder under `XDG_RUNTIME_DIR` (references to its parts rewritten, a
  content policy that blocks scripts and forms) and opens it with `xdg-open`; the
  launcher registers it (`web-archive`, in HKLM: Wine's shell does not read per-user
  classes) and `PREFIX_REVISION` 2 applies it to existing prefixes.
  `tests/webarchive-test.py`.
- **The runner update could still hang**: 0.1.3's `COMPlus_NoGuiFromShim` covered
  `run` and `wine` only; `repair` waited over 10 minutes on the .NET dialog. Every
  command now runs the update first (`runner_env`).
- **White bands around teaching callouts** ("Relaxed or tighter layout?",
  "Introducing Dark Mode"). A callout's window region trims an 11 pixel strip and
  shapes its beak; its DirectUI child draws the whole client area on a GPU surface,
  which Windows clips to the region and a Wayland subsurface does not. winewayland
  now crops GPU children to the region's largest rectangle: the bands are gone (9 px
  of white before), the beak with them. Outlook's main window has a full-window
  region and is not cropped.
- **Capture devices for PowerPoint.** `mf` makes microphone sources (live, mix format
  and 16-bit PCM) and implements `MFCreateDeviceSource(Activate)`; winegstreamer lists
  cameras through GStreamer's device monitor and makes camera sources (each size,
  largest first, up to 30 fps, NV12/YUY2/RGB32; newest frames kept, older dropped with
  a discontinuity). `tests/capture-fixture.sh` starts a private PipeWire with no
  hardware, a tone microphone and PipeWire's test pattern camera; `tests/mf-capture.c`
  passes 34 of 34 against it. PowerPoint's Cameo opens the camera and pulls frames.
- **Composition swap chains.** `CreateCompositionSurfaceForSwapChain` makes a surface
  that draws the swap chain's latest frame (copied into a drawable texture, since the
  buffers are render targets only; presents found by polling the present count on the
  animation timer). DXVK's composition swap chains are enabled by the launcher when its
  bundle counts their presents (`runner/patches/dxvk-composition-present.patch`;
  before, every present tried and failed to make a Vulkan swap chain). Runner updates
  now reinstall DXVK in prefixes that use it.
- **Cameo shows the camera,** in the editing view and in the slide show. Two causes:
  DXVK reported a composition swap chain's present count from its Vulkan presenter,
  which never presents one, so the count stayed 0 and the compositor never took
  PowerPoint's frames (the patch now reports DXGI's own count for windowless swap
  chains); and the slide show masks the picture with Direct2D's Luminance To Alpha,
  which d2d1 lacked, so every frame failed with D2DERR_EFFECT_IS_NOT_REGISTERED. d2d1
  now has it, and draws Grayscale, Saturation and Hue Rotation (registered before but
  drawn unchanged) through the colour matrix path; `tests/d2d-effects.c` checks each.
  A live 1080p Cameo costs about 0.58 cores, about 0.18 of them ours (conversion,
  PipeWire); PowerPoint's own per-frame work is the rest.
- **Windows whose size has no exact scale** (one size in five at 125%) were shown a pixel
  larger than their image, filled from the buffer beyond it: a white line under Word's
  save prompt. They now take the next smaller surface size and show one to one.
- **Publisher textbox crash fixed (24 November).** The null interface dereferenced at
  `MSPUB.EXE+0x60F1A4` belongs to the text engine's undo manager; the main
  `QSManager_GetInstance` singleton initializes successfully. Publisher creates a temporary
  compound file with mode `0x4011012`, then PTXT9 reads its mode through `IStorage::Stat`,
  clears `STGM_TRANSACTED`, and creates its `CONTENTS` undo stream. Wine exposed the
  root-only `STGM_DELETEONRELEASE` flag in Stat, so CreateStream rejected the derived
  `0x4001012` mode with `STG_E_INVALIDFUNCTION`. Stat now omits that lifetime flag;
  file deletion on final release still works. Directly invoking Publisher's undo-manager
  initialization in the isolated process changed from `0x80030001` to `S_OK`.
  The storage32 regression suite passes 19,036 checks on both architectures (six
  existing todo results, zero failures); the original runner fails eight assertions in
  the four new named/unnamed, direct/transacted cases. Publisher automation passes
  143 checks, including 25 textbox create/format/undo/redo cycles and saved text after
  reopening, plus PDF export. Interactive typing remains unverified because this test
  account's Publisher is read-only. The separate, previously recorded automation
  shutdown hang remains: all checks finish, but cscript/Publisher need timeout cleanup.
  Shared-storage regressions also pass: Word 11, Excel 17, PowerPoint 8 checks,
  including document/PDF verification and process exit. Both patched ole32 modules
  are installed in the user's local runner, which the installed launcher selects.
- **Sharp text at fractional scales.** At 125% most GPU children (Word's ribbon, panes,
  document) were shown a pixel or two larger than their image, because the driver
  rounded position and size separately; the compositor resampled them. Edges now land on
  their device pixels (one position in five at 125% cannot, and is rounded outwards), which
  also removed white lines along Word's task panes in a restored window. OneNote's page
  text was smeared because d2d1 drew ClearType's three-samples-a-pixel coverage through a
  single channel mask; it now uses grayscale coverage. Still seen once: a white line under
  OneNote's ribbon after dismissing its sync prompt, from a one pixel tall layer; not
  reproduced since.
- **Touchpad scrolling.** The Wayland driver sent only discrete wheel steps, so a
  touchpad's two finger scroll did nothing in any window. It now sends high resolution
  wheel steps (`axis_value120`, seat version 8) and turns finger pixels into wheel units
  (2 a pixel, carried until the axis stops), and continues a flick with decaying speed
  (0.3 s time constant) as Windows does for precision touchpads.
- **Partial composition redraws.** Idle Word redrew its whole document 12 times a second
  for the fading caret (2-4 ms each). Frames where only appearance changed now redraw
  where the changed visuals were; idle Word went from about 80 to 31 ms/s.
- **Not done: cross-process COM speed.** An `Invoke` on automation Excel takes a median of
  600 us (Windows: about 100). Event and message wakeups are cheap here (3.5 and 16 us);
  the cost is Excel's own per-call UI work, about 103 wineserver requests a call (19
  `GetProp` of one atom, hook chains, CLSID registry reads for two WIC factories). A
  property cache needs a shared-memory serial, a server protocol change.
- **Mail and document pictures showing a red X.** Office adds an empty
  `Authorization: Bearer` probe to every picture request; hosts such as
  raw.githubusercontent.com (404) and S3 (400) refuse it. WinHTTP now sends such a
  request once more without the probe when it is refused without a challenge (a 401 or
  `WWW-Authenticate` still goes to authentication). Whether Windows retries the same way
  is not known; the pictures do show there, and now show here (Word page and Outlook
  mail checked).
- **Wheel scrolling glides in Word.** `TryUpdatePositionWithAnimation` follows the
  animation's key frames and easing over time instead of jumping: four wheel steps now
  move the page in 44 eased steps of about 200 ms each, for the same 192 pixels.
- **Idle CPU.** winebus's SDL thread polled every millisecond (SDL has no real wait
  without its video subsystem); it now sleeps 10 ms between polls with devices present
  and 250 ms without. Idle Excel with all Wine processes: 9.5 ms/s before, 1.5 after;
  idle PowerPoint 4.0 ms/s (27 on 26 October).
- `tests/functional/outlook.vbs` purges its leftover folders from Deleted Items, which
  had filled after about twenty runs and failed "add folder" on every runner: 28 of 28.

## 24 November: personal account sign-in, and the runner update that never finished

Released in 0.1.3 (scopes, update hang) and 0.1.4 (client_info). Outlook now signs in to
a personal Microsoft account on the live install and opens the mailbox.

- **Personal account tokens had no client_info.** With the scopes fixed, the broker
  got a token and Outlook then showed "An unexpected error occurred", tag 649k9,
  code 0. Office's request sets `x-client-info` and `oauth2_batch`, and builds the
  account from `client_info` (base64url of `{"uid":oid,"utid":tid}`), which
  `login.microsoftonline.com` returns and `login.live.com` does not. The personal
  account id token is a v2 token from `https://login.live.com` with `oid`, `tid`
  (the consumer tenant), `preferred_username` and `name`; the broker now builds
  `client_info` from `oid` and `tid`. Signing in from a saved refresh token works
  too (no device code the second time). `+onlineid` now traces the property keys
  and account fields Office reads, without values.
- Open: Outlook's teaching callout ("Relaxed or tighter layout?") draws its
  shadow offset from the callout.

- **Personal Microsoft accounts could not sign in, in any app.** Adding an
  Outlook.com account in Outlook opened the device code page, the user approved
  it, and Outlook then showed "Something went wrong [7q6ca]", code 2147942405
  (0x80070005). That code was ours: the personal account flow in
  `onlineid/device_code.c` sent the work account defaults (`openid profile email
  offline_access`) with Office's scopes, and `login.live.com` refuses
  `offline_access` from Office's personal account client (`00000000480728C5`)
  with `invalid_grant` ("one or more scopes requested are unauthorized") once the
  code is approved. It returns a refresh token without it. Replayed against the
  server with that client: `service::outlook.office.com::MBI_SSL` alone and
  Outlook's own `service::outlook.office.com::MBI_SSL openid profile` are granted
  (access, refresh, id token); either with `offline_access`, and `openid profile
  offline_access`, are refused. Sign-in and refresh now send Office's scopes
  minus `offline_access`, and log the server's error (`WINEDEBUG=warn+onlineid`)
  when it refuses. The refresh path had the same scopes, so a sign-in that had
  worked would have failed at its first refresh.
- **The first start after a runner upgrade could hang forever.** `wineboot -u`
  registers the 32-bit `mscoree.dll` again; with .NET 4.8 in the prefix that is
  Microsoft's shim, which shows a modal "This application could not be started"
  box, and wineboot waits on it. The launcher now runs the update with
  `COMPlus_NoGuiFromShim=1`; the same update finishes in 13 s instead of hanging
  past 600 s.

## 23 November: caret, wheel scrolling, Alt+Tab key tips, scrolling placeholders

Released in 0.1.2 and installed the same night. Reported against Word, checked in
the isolated session.

- **Text caret missing.** Word blinks its caret by starting `Opacity` key frame
  animations every 550 ms and moves it with `Offset.X` animations. Wine's
  `Visual.StartAnimation` changed the value without asking for a commit, so the
  caret stayed in whatever state the last unrelated redraw caught. After typing it
  was often hidden for seconds and arrow keys moved it invisibly. Measured before:
  hidden 1.4 s after Ctrl+End, 4.6 s after typing (through four arrow presses).
  After: solid while typing or moving, 0.5 s blinks when idle, longest gap 0.55 s.
- **Key frame animations run over time** (`windows.ui/composition.c`). They used
  to jump to their last key frame. Animations on visual `Opacity`, `IsVisible`,
  `Offset`, `Scale`, `CenterPoint`, `RotationAxis`, their components, and inset
  clip insets now keep their key frames, easing (linear, cubic Bézier, steps),
  delay, duration and iterations. Each commit writes their current values, and a
  thread timer on the committing thread raises CommitNeeded while any run.
  Reading a property while it animates returns its value from before the animation,
  as on Windows. Word reads the caret offset back and adds the glyph advance, and
  reading the animated value put the caret between pixels. Setting a property or
  starting another animation on it stops the running one. Scoped batches complete
  when the animations started inside them end, not inside `End`. Animations with
  expression key frames still go straight to the end.
- **Inset clips**: setters now request a commit, and `StartAnimation` applies the
  animation. It used to be ignored.
- **Scrolling placeholders.** While a page's tiles are late, Word shows a 30%
  opacity placeholder (a page image a tenth of the size, stretched) and fades it in
  over 100 ms. Old content is hidden 100 ms after its replacement arrives
  (`IsVisible` false at 0.909 of 110 ms). Before the clock, the placeholder appeared
  at once over finished text and hiding happened at once. The placeholder was also
  sampled nearest-neighbour: surface brushes defaulted to `NearestNeighbor`, and
  Windows defaults to `Linear`. Word never sets the mode. Together these produced
  the grey text with light blocks reported during scrolling. Open: while the
  scrollbar thumb is held, Word keeps the (now soft) placeholder over the page
  until release (0.1-0.4 s after). That is Word's own decision; no Windows baseline.
- **Broken build fixed.** 0eaa329 added `WARN`s inside two unbraced `if`s in
  `composition.c`. One did not compile; the other would have made drawing surface
  QueryInterface fail for every interface. windows.ui had not been rebuilt since
  3 November, so nothing shipped with it.
- **Wheel scrolling moved the scrollbar but not the page** in the installed
  0.1.1 runner: Word scrolls with `InteractionTracker.TryUpdatePositionWithAnimation`,
  which that runner accepted and ignored (dragging uses `TryUpdatePosition`). Fixed
  on 2 November by 32c12b7, never installed. Checked: 48 px per notch both ways.
  The scroll still jumps; tracker animations do not run over time yet.
- **Alt+Tab left Word in key tip mode** (`winewayland.drv/wayland_keyboard.c`). On
  keyboard leave the driver released the held keys while the window was still
  foreground, so Word saw Alt down and up, a lone Alt tap, and showed its key tips.
  The next key typed after coming back ran a command. Leave now deactivates the
  window first (if focus did not move to another of our surfaces and our window is
  still foreground), in the window's thread, then releases the keys. The key-up
  goes to the desktop window, as on Windows. Reproduced with KWin activating
  another window 100 ms after Alt went down; 0 of 6 after.
- **Flicker**: not reproduced in synthetic scrolling and typing (flash detector, 0
  events before and after the clock). The placeholder and early-hide mechanisms
  above are the candidates found.

Checks after the changes: office-suite 36/36, Outlook functional 28 PASS, chart UI
round trip 3/3, Word backstage and ribbon switching. Harness: `tests/eis-input.c`
gained `wheel N` and `smooth DY`. The isolated session's virtual output is
2048x1280 at 1.25 while Wine draws for 2560 wide, so KWin scales windows by 0.8
there: a one-pixel caret reads light grey in screenshots. The live display is
2560x1600 at 1.25 and is not scaled.

## 4 November, night: placeholders replaced

The DLLs added for Office's imports on 3 November answered "nothing here". They
now do the real work where Office uses them:

- **Extended Linguistic Services** (`elscore`). Office's RichEdit and Outlook's
  MAPIPH ask for one service by GUID, Microsoft Script Detection
  (`{2D64B439-6CAF-4F6B-B688-E5D0F4FAA7D7}`). It is now installed: the text is split
  into runs of one Unicode script, named by ISO 15924 code. Common and inherited
  characters join the run before them, or the first run when they lead. Surrogate
  pairs count as one character. Service enumeration filters by GUID, category and
  content type. Recognition runs synchronously or, given a callback, on the thread
  pool. The property bag frees what the service allocated. `MappingDoAction` now
  has the documented signature (bag, range index, action id). The spec had it wrong.
  The public `elscore.h` and `elssrvc.h` headers are added.
- **One Unicode script table.** `tools/make_unicode_scripts` generates
  `include/wine/unicode_scripts.h` from Unicode 17 `Scripts.txt` and
  `PropertyValueAliases.txt`. `GetStringScripts` used a hand-written table of about
  60 ranges. It now uses the generated table, so every script is covered, and it
  reads surrogate pairs. `winnls.h` declares it and `VerifyScripts`.
- **`SrpIsTokenService`** reads the token. It reports a service for LocalSystem,
  LocalService and NetworkService, or for a token holding the enabled SERVICE group.
  Office uses only the enterprise ID and policy queries. They report no enterprise
  and no policy, which is the true state of an unmanaged machine.
- **`WscRegisterForChanges`** returns a real registration that
  `WscUnRegisterChanges` removes exactly once. Health stays "not monitored",
  because there is no Security Center service.
- **`MFCreateSensorActivityMonitor`** (PowerPoint) returns a monitor that holds its
  callback and starts and stops. The `IMFSensor*Activit*` interfaces are added to
  `mfidl.idl`, with IIDs checked against PowerPoint and windows-rs. Wine's Media
  Foundation offers no video capture devices, so no sensor activity is reported
  (see the camera item under open items).
- **Single File Web Pages (MHT).** Office checks that `CLSID_IMimePropertySchema`
  (`{FD853CED-...}`) is registered before it saves MHT. inetcomm now provides and
  registers it. Word and Outlook then write the archive themselves. Excel reads MHT
  through inetcomm, which needed real work:
  - `IMimeBody::GetData` converts between encodings: decoded (binary, 7bit, 8bit,
    internet charset), UTF-16 in the body's charset, and re-encoding to base64 or
    quoted-printable. It also decodes uuencode. `IET_CURRENT` gives decoded content,
    because Excel parses it as HTML without asking for the transfer encoding.
  - `IMimeMessage::ResolveURL` finds a part by `Content-Location` (a URL, a DOS path
    or a URL relative to a base) or by `cid:` Content-ID.
  - Message-level `Get/Set/Delete/QueryProp` act on the root body's headers.
    `Set/Delete/QueryBodyProp` and `IMimeBody::QueryProp` are implemented, and
    `GetProp` with `VT_EMPTY` returns the stored value.
  - The read-only body stream now has `Stat` (stream type), `Clone`, and access errors
    for writes.
  - Fixed a crash: TRACE and FIXME messages printed property names as `%s`, but names
    can be `PIDTOSTR` ids. FIXMEs are on by default, so this could crash outside debugging.
  - `runner/build.sh` now updates existing prefixes when a changed module's
    `WINE_REGISTRY` resources differ, not only when the module is new. Otherwise
    inetcomm's new class would never be registered.
  - `formats.vbs` now saves and reopens MHT in Word and Excel (50/50), and
    `outlook.vbs` saves a mail as MHT (28/28). `tests/mime-web-archive.c` (24 checks)
    passes, as do Wine's inetcomm tests (474 checks, no failures).
- **Composition logging.** The QueryInterface methods of Wine's `windows.ui`
  composition objects, and about a dozen implemented methods, logged a FIXME on every
  call: tens of thousands per Word session, hiding real gaps. They now TRACE, and
  QueryInterface WARNs only for an interface it lacks.
- Tests: `tests/els-script-detection.c` (23 checks) and
  `tests/security-sensor-apis.c` (14 checks) pass.

## 4 November, later: PowerPoint exports video

- **File > Export > Create a Video failed every time** (status "failed" after a few
  seconds, no file). PowerPoint renders frames as ARGB32 Direct3D surfaces and hands
  them to Media Foundation's sink writer with an H.264 MP4 as the target. Wine's sink
  writer could not convert or encode (`SetInputMediaType` was `E_NOTIMPL`) and could
  not finalize a file (`Finalize` was `E_NOTIMPL`). It now puts a video processor, an
  encoder or both in front of the sink, found through `MFTEnumEx`, feeds samples through
  them, drains them on `Finalize`, waits for the sink to take everything and finalizes
  it, asynchronously when the application gave a callback. Getting PowerPoint's video
  out also needed fixes in winegstreamer's MP4 sink and muxer:
  - The sink took no presentation clock (`SetPresentationClock` was a stub), so it never
    started, and it never asked for samples (`MEStreamSinkRequestSample`).
  - Two reference leaks, one in the sink writer's `AddStream` and one in the sink's
    `BeginFinalize`, kept the MP4 file open after finalizing, so nothing could read it.
  - Samples reached the muxer with no decode time, so MP4 timing came out as zero.
    PowerPoint also gives some frames the same time as the one before; GStreamer's
    parser then drops their time and the muxer stops. Times are now made to increase.
  - The encoder's input type kept winegstreamer's default 1920×1080 frame size while
    PowerPoint renders at 852×480; it now takes the frame format of what it encodes to,
    and NV12 is preferred, since I420 at widths like 852 has a different plane layout in
    Media Foundation and GStreamer (a winegstreamer bug, not fixed here).
  - A missing timestamp on a drained encoder sample is filled in.
  A 3-slide deck now exports as an 852×480 H.264 MP4 of 3.08 s with 77 frames, and its
  frames show the slides. `tests/mf-sink-writer-encode.c` writes and reads back an MP4
  through the sink writer, with and without a callback; `tests/functional/media.vbs`
  exports a deck, inserts the video and saves (10 of 10).
- **Reading video crashed decoding on machines with GStreamer's NVIDIA plugins:**
  `nvh264dec` gave frames in CUDA memory, which Wine's parser accepted and its videoflip
  then refused. The parser now asks for system memory. Inserted videos now get their
  length and poster frame.
- **Saving as a Single File Web Page (MHT)** was refused in Word and Outlook ("You
  need to have Microsoft Outlook Express or Windows Mail installed"). Fixed on
  4 November, night (below).
- Also checked by hand, without faults: Outlook recurring appointments, flags, a filtered
  `Restrict`, `AdvancedSearch`, a second data file, and saving items as MSG, HTML, text,
  iCalendar and vCard. Rules report "This store does not support rules", as they do on
  Windows for a data file with no account. Word footnotes, a table of contents, tracked
  changes, comparing documents, equations, SmartArt, embedded charts, mail merge from an
  Excel file and XPS export; Excel tables, pivot tables with a slicer, conditional
  formats, sparklines, goal seek, dynamic array and LAMBDA formulas, the newer chart types
  and chart image export; PowerPoint SmartArt, Morph, sections, slide image export and
  reusing slides from another file.
- **Excel's Power Query (Data > Get Data) did not start.** Its engine is .NET, and on
  wine-mono `PluggableProtocolManager.RegisterProtocol` failed while the add-in started,
  so every query failed. Setup now installs Microsoft's .NET Framework 4.8 (winetricks
  `dotnet48`, about 120 MB), and existing installs get it once at their next start; a
  failed download only warns. The .NET installers copy Windows 7's `uiautomationcore`,
  `dxva2` and `evr` over Wine's, and the old `uiautomationcore` has no class factory, which
  broke UI Automation; setup keeps Wine's three. `tests/functional/powerquery.vbs` imports
  a CSV, filters and types it, loads it into a table and saves (8 of 8).
- **Playing a video in a slide show ended PowerPoint.** It asks the media engine for
  its timed text (captions) service, `MF_MEDIA_ENGINE_TIMEDTEXT`, and stops itself with
  an assertion (tag `0x1d7815d5`) when there is none. The media engine now implements
  timed text (`dlls/mfmediaengine/timedtext.c`, interfaces added to `mfmediaengine.idl`
  with the Windows SDK's layout): tracks from WebVTT (cue settings, REGION blocks,
  markup and entities), SRT (with `<font color>`) and TTML (styles, regions, nested
  timing, spans and line breaks, read with xmllite), from byte streams or URLs, or built
  by the application with text and data cues; regions, styles and per-run formatting;
  and notifications, delivered in order on a worker, for tracks added, loaded, selected
  and removed, errors, and cues becoming active and inactive as the playback position,
  shifted by the cue time offset, enters and leaves them. `tests/mf-timed-text.c` covers
  all of it, with cues firing within one 40 ms poll of their times during playback.
  Videos play in slide shows (`media.vbs`, 13 of 13).
- **Open: PowerPoint shows no captions button for a video with a caption track.** A deck
  whose video carries a WebVTT track (`p173:tracksInfo`, MS-PPTX 2.13) opens and keeps it
  on saving, and in a slide show PowerPoint asks the engine for timed text, its in-band
  text tracks and notifications, but never hands it the caption file, and the video's
  control bar has no CC button. PowerPoint parses WebVTT itself; its strings name a
  feature gate, `ReconcileOOBCaptionTracks`, around out-of-band caption tracks. Not
  resolved.

## 4 November: Word could not open PDFs, and the Excel chart crash explained

Tested in the isolated session; Outlook, OneNote and the format test without a network.

- **Word failed to open any PDF** ("The last time you opened it, it caused a serious
  error"). Word converts a PDF through Office's `IConverter`, a custom interface
  marshalled from Office's type library, which is a 32-bit one (`SYS_WIN32`). Since
  `1c89057` (2 November) oleaut32 reports such a library's vtable size in this
  process's pointer size, but rpcrt4 still divided it by the library's 4 bytes, so
  every proxy and stub it built from a 32-bit library had twice the slots. Each
  method became a forwarder to a base proxy that does not exist, and the first call
  read through NULL. This affected every early-bound call into Office across
  processes or apartments; late-bound `IDispatch` calls, which all the other tests
  make, go through a different proxy. rpcrt4 now takes the slot size from the
  interface's own function offsets. The same commit also made `LayOut` of a library
  built in memory start from its parent's size in the parent's unit, so a 32-bit
  library built by a 64-bit process got a wrong size too; it is converted now.
  `tests/typelib-marshal-win32.c` builds, registers and marshals a 32-bit library
  (6 of 6; the old rpcrt4 crashes at the first call). Word opens and converts its
  own PDF, and an Excel VBA macro that drives Word with early binding now returns
  (`tests/functional/vba.vbs`, 5 of 5; with the old rpcrt4 it never did).
- **New test, `tests/functional/formats.vbs`:** Word saves and reopens doc, rtf, htm,
  odt, pdf and txt; Excel xls, csv, ods, xml, htm and PDF export; PowerPoint ppt, odp
  and pdf. 44 of 44. Copying an Excel range and chart into Word (OLE object, RTF, HTML,
  metafile, EMF, bitmap, text) and PowerPoint, and Word content back into Excel, also
  ran without a fault (by hand, not a committed test).
- **The Excel crash after an embedded chart edit was the test**, see its entry below:
  0 in 80 PowerPoint rounds since. Two combase bugs found on the way are fixed.
- Regression after all of it: chart UI 8/8, suite 10/10 (Word, Excel, PowerPoint),
  Access 41/43 (the known XML export and compact), Publisher 17/17 (the known hang
  after `Quit`), Outlook 27/27, OneNote 9/10 (Search), formats 44/44.

## 3 November: running every ribbon command, and missing imports

To find crashes rather than wait for them, `tests/mso-crash-hunt.py` runs every command
an app offers, one at a time, in the isolated prefix with no network. Commands come from
`CommandBars.FindControl` over control ids 1 to 45,000, or `DoCmd.RunCommand` 1 to 999 in
Access. `tests/dialog-closer.c` closes each dialog after it has painted. A crash or a hang
of 40 s is recorded with its command and the app is started again at the next one.

| App | Commands run | Crashes | Hangs |
|---|---|---|---|
| Word | 1,149 | 0 | 7, all the desktop file chooser |
| Excel | 1,409 | 0 | 1, Open |
| PowerPoint | 1,012 | 1, New Comment (fixed) | 1, Open Favorites |
| Access | 992 | 1, RunCommand 301 (fixed) | several, inside ACE |
| Publisher | 696 | 0 | Print, Open |

Under Wine, calling a function a DLL does not have ends the process: a missing export
is an "unimplemented function" stub, and a delay-loaded DLL that cannot be found raises
`0xC06D007F`. Both only fire when the code runs. `tests/import-gaps.py` reads the
static and delay imports of every Office binary, by name and by ordinal, and lists what
the runner and the prefix do not provide.

- **Access crashed on RunCommand 301 (Create Shortcut).** `HlinkCreateShortcutFromString`
  and the rest of hlink's shortcut family were missing. They now write and read
  Internet Shortcut files, as on Windows.
- **PowerPoint crashed on New Comment.** `elscore.dll` (extended linguistic services) did
  not exist. It now exists. Script detection was added on 4 November.
- **Other imports that would have ended the process** are now present: `srpapi` and
  `wscapi` (enterprise data protection and security center, both reporting nothing
  configured, never "protected"), `mfsensorgroup`, kernelbase memory offers,
  `GetStringScripts` and `VerifyScripts`, `GetDurationFormat(Ex)`, the package
  functions (`OpenPackageInfoByFullName`, `GetPackageInfo`, `ClosePackageInfo`,
  `PackageFamilyNameFromFullName`, `PackageFamilyNameFromId`,
  `FormatApplicationUserModelId`), `SetThreadpoolWaitEx`, crypt32 chain selection
  and time stamps, `CoCancelCall`, `RegDisablePredefinedCacheEx`, user32's pointer
  frame functions, `InheritWindowMonitor` and `IsImmersiveProcess`, uxtheme panning
  feedback and theme animation queries, `UiaDisconnectAllProviders`,
  `UiaIAccessibleFromProvider`, `DeleteAppContainerProfile` and
  `DeriveAppContainerSidFromAppContainerName`. The AppContainer SID and the publisher id
  use Windows' derivations and match known values (Edge's `S-1-15-2-3624051433-...` and
  `8wekyb3d8bbwe`).
- `runner/build.sh` now builds new, untracked modules. When a module is new to the
  installed runner, it gives `wine.inf` a new time, so existing prefixes update and get the
  DLL. Otherwise it keeps the installed runner's time, so a rebuild does not update them.
- **A runner upgrade broke printing and dropped Office's registrations.** Wine
  updates a prefix by itself when `wine.inf`'s time changes. That update dropped the
  fallback layout printer (Excel: "No printers are installed", so no PDF export) and the
  registrations TuxOffice makes at setup. The launcher now runs the update itself before
  starting Wine (`run`, `wine`, `cmd`), then sets up the printer, chart proxies,
  Installer components, shell settings and virtual registry again. Wine writes the
  prefix's stamp with a CRLF ending, which the comparison has to allow for, or every start
  would update.

Left alone on purpose: `slc.dll` and `slwga.dll` (Windows genuineness checks). Also
not fixed: DXVK's `d3d11` lacks `CreateDirect3D11DeviceFromDXGIDevice`. Gaps that are
only in components Office rarely loads are also left: ALPC and WNF in `coremessagingxp`,
`inkobjcore`, and some ninput and mscms ordinals.

Harness notes: since the host dropped `lib32-freetype2`, the 32-bit `start.exe` that
launches each `wine` command prints a FreeType warning on stderr. Helpers' answers are
now read by line. OneNote's "How do you want to start OneNote?" prompt follows from
`OneNote\General\ConsecutiveEarlyCrashes`, which the harness's kills raise. Its dialog
exposes no accessibility tree, so the regression clears the counter instead.

Still open from the hunt: Publisher's Print raised a first-chance access violation in
oleacc's `client_get_state`, reached from an RPC stub with a bad out pointer. The RPC
layer catches it and the call fails. A cross-apartment test with ten child id types did
not reproduce it.

Regression on the final build: suite 10 rounds (Word and Excel 10/10, PowerPoint 7/10, all three the
Excel crash in "Open: Excel crash after an embedded chart's workbook closes"), chart UI 8/8, Access 41/43, Publisher 17/17, Outlook 27/27, OneNote 9/10 (Search).

## 2 November: the rest of the suite (Outlook, OneNote, Access, Publisher)

Tested in the isolated session on a clean copy of the prefix, with a real
sign-in (device code, tokens in `tests/memory-secret-service.py`, memory only).
Outlook and OneNote ran with no network at all (`unshare --net`), on a local
data file and a local notebook, so no real mailbox or notebook was touched.

### What was wrong

- **Office's virtual registry was empty, in every app.** Click-to-Run merges
  per-package hives (`root\vreg\*.vreg.dat`) into `VirtualRegistry.dat`, which
  App-V overlays on the registry of Office's processes. Its own database records
  these as up to 2 MB each; under Wine all of them end up as 8 KB hives holding
  only `ROOT\REGISTRY`, so about 27,000 keys were missing. The merge reports
  success. Symptoms included VBA never loading (`Vbe71DllPath`). `lib/c2rvreg.py`
  reads the originals from the payload through Click-to-Run's database, checks
  each SHA-256, parses the hive format and imports the result where App-V reads
  it. Setup, install and `repair` do this; existing installs get it on their next
  start (`update_prefix`). VBA macros now run in Word, Excel and Access, which
  they did not before. Why the merge empties the hives is still not known.
- **Explorer died during about 1 in 3 starts of any app** (7 of 21; 0 of 20 after
  the fix). wineserver compared the number of desktop users with the manager's
  thread count, which also counts threads without a desktop, so it could close
  the desktop under running apps. Every later process then got its own desktop
  window and could not see the others' windows. It now checks whether any other
  process is on the desktop. Polling with a Wine process hides the race.
- **Access crashed opening any database:** Windows' OID table names the CNG
  algorithm of each hash and Wine's did not, so Access built a string from NULL.
  crypt32 now has them for hash, public key and signature OIDs (and SHA-512
  ECDSA). Conformance: `oid` 175 tests, 0 failures on both runners.
- **Outlook crashed closing a message and opening the Calendar:** Office treats a
  missing `ICompositionSurfaceBrush2` and `InteractionTrackerInertiaRestingValue`
  as fatal. Both are implemented, the brush with its transform. Resting values are
  stored, but inertia modifiers are not applied yet: scrolling works without snapping.
- **Outlook's Month view was blank.** Its week rows sit near y=262,000 in a large
  scrolling layer, and Outlook moves there with `TryUpdatePositionWithAnimation`,
  which Wine accepted and ignored. Animated tracker updates now go to the final
  key frame, as animations on visuals already do.
- **Access's one-click Form and Report crashed.** Three causes in `oleaut32`: a
  coclass's default dual interface must resolve to its dispatch view (Access
  computes a vtable offset from it, which overflowed, error 0x717D);
  `SetFuncCustData` and its siblings, `DeleteTypeInfo` and the member deletions
  were stubs (error 0x717E); custom data rejected small integer and boolean types.
- **ADO on Access's own connection failed.** `WrapDSOandSession` was a stub, and
  `Recordset.Open` refused VBA's by-reference variants. Queries now get their cursor
  and lock properties, and `RecordCount` counts through `IRowsetLocate`, because
  Access's provider reports no count of its own.
- **Virtual registry paths ignored App-V's folder merge.** A path that only the
  package supplies, such as `MSCDM.DLL`, now names its place in `root\VFS`.
- **Word, Excel and PowerPoint could hang for good on exit.** When the server frees
  a shared object it zeroes its id. `get_shared_class` and four similar functions
  read "id 0" as "not locked yet" and retried forever, here with `user_lock` held,
  so the thread that would unlink a class being destroyed queued behind the spinner
  and every other thread followed. `get_shared_input` already guarded this. Found
  with gdb attached from outside a user namespace, because `winedbg` injects a thread
  that needs the stuck loader lock. Permanent hangs: 4 of 60 suite runs before, 0 of
  84 after.
- **Excel import in Access could fault or misread values.** `ACEEXCL.DLL` builds a
  `VT_BSTR` variant from a plain string with no length prefix and converts it to
  `VT_R8`. Wine's `VariantChangeTypeEx` copied the source first, trusting the bytes
  before the string as a length (607 MB in the case captured). Conversions from
  strings now borrow the source. `ERROR_NOACCESS` during import: 8 of 119 runs with the
  failure type recorded before, 0 of 108 after.
- **OneNote's offline first-run dialog showed no way forward.** "Continue Anyway" is
  a `BS_PUSHBOX`, a button with no face or frame, only text. Wine's button classes had
  no painter for that type and drew nothing. Both `user32` and `comctl32_v6` now draw
  it. Checked by screenshot and `BM_CLICK`; a physical pointer click was not tested.
- **PowerPoint flashed white on entering a slide show.** Wine fills a new window
  surface with white, and the slide show window shows that first, faded in by KWin, for
  about 150 ms at 56 fps capture. A full screen captionless popup now starts in its class
  brush's colour, which is black here, or black with no brush. Other windows keep the
  white default. Peak brightness on entry went from 240 to 58, the editor's own level.
- **Outlook crashed on opening People, every time after visiting Calendar.** Two causes,
  both reported as fatal: `Windows.Graphics.Capture.GraphicsCaptureItem` did not exist
  (Office takes a missing class for a lost device, while a failed `CreateFromVisual` only
  makes it go without), and `CombineWithGeometry` was a stub, needed for round avatars.
  The class now exists and reports capture as not implemented. Geometries now combine by
  flattening, splitting edges at crossings and keeping those that bound the result, as
  polylines. 39 switches across Calendar views, People and Mail ran without a fault.
- **Direct2D drew arcs as straight lines.** `AddArc` now makes Bezier curves.
- **Every composition target had its own Direct3D device,** each with DXVK's worker
  threads. They now share one per rendering thread. Five rounds of switching in Outlook:
  4 devices instead of about 49 for eight rounds, 283 threads after round one instead of
  395, and growth of about 11 threads a round instead of 86.
- **PowerPoint slide thumbnails stayed blank in any deck without a chart.** Each new
  thumbnail is faded in through an arithmetic composite effect, and Office animates its
  amounts with `StartAnimation` on the effect brush, which returned `E_NOTIMPL`. The fade
  stayed on its first source, a blank surface, with the rendered slide unseen behind it.
  A chart hid this by causing a second rendering pass that does not fade. Scalar
  animations now store their final value, and expressions are evaluated when drawing.
- **Office could freeze for good on a message for a dead window.** Another thread looks up
  a window's owner and posts `WM_WINE_UPDATEWINDOWSTATE` just as the window is destroyed, so
  the message outlives it. Under `PeekMessage` with `PM_NOREMOVE`, win32u handles an internal
  message through a nested peek filtered on that window. The server rejects the dead handle
  without removing the message, and the outer loop finds the same message again. The UI
  thread never returned from `PeekMessage`, using about 44% of a core with no window showing.
  It was seen as Excel never exiting after `Quit`, but nothing ties it to `Quit`. Read from
  the stuck process: nested peek returning -1, window `IsWindow` false, no handler or post
  reached in 60 s. The nested peek now matches on the message alone. Excel lingered in 2 of
  4 rounds before, 0 of 70 after.
- **Long sessions leaked memory and threads.** Two separate leaks, seen while switching between
  Mail, Calendar and People in Outlook. Over ten rounds, before: threads 284 to 376, and about
  24 MB a round. After: threads flat, and about 5 MB a round, falling.
  - `wayland_restack_client_surfaces` never freed two buffers. A tracking `malloc` shim put
    175 MB over 12 rounds on those two lines. Restacking happens in every app, so this was
    not particular to Outlook. Native memory is now flat, 39 MB to 41 MB over 12 rounds.
  - The compositor's target list kept its own reference to every composition target for as long
    as the compositor lived, so one Office had released, or whose window was gone, kept its
    swapchain and was still visited by every commit. Each swapchain brings a `dxvk-frame` thread,
    and these grew by 9 a round. Commits now drop such targets.
- **A workbook with a modern chart could not be saved.** Adding a Waterfall, Treemap, Sunburst,
  Histogram, Funnel or Box chart made every later save fail with "Document not saved". These
  charts are written by `chart.dll` through XmlLite, which calls
  `WriteAttributeString("xmlns", "a", "http://www.w3.org/2000/xmlns/", ...)`. Wine rejected any
  URI on that prefix, where only one other than its own reserved URI is wrong. Six such charts
  now save and reopen looking the same, in Excel; PowerPoint saves a Waterfall chart. Word's
  object model refused to create one in the test, so Word's save of them is untested, though
  it uses the same `chart.dll`.
- **Scatter charts drew no points.** Excel draws their markers with `DrawSpriteBatch`, which did
  nothing on bitmap targets. It now draws each sprite, one at a time, so a chart with a very
  large number of points may be slow; that has not been measured.
- **Shape effects blanked whole slides.** On screen, any slide with a glow, soft edge or
  reflection drew blank in the editor and thumbnails, and a slide show stayed on the previous
  slide while reporting that it had moved on. PDF export was fine. Shadows came out hard and
  black. There were several causes, in order of discovery:
  - Office's custom Direct2D effect ("Alpha Threshold", in `GFX.DLL`) calls
    `ID2D1DrawInfo::SetInputDescription`, a stub returning `E_NOTIMPL`, so creating the effect
    failed and Office dropped the drawing.
  - Nothing could run a custom effect's own pixel shader. A generic pass now does it, giving
    the shader Direct2D's standard inputs. This covers single-transform per-pixel effects.
    Alpha Threshold, BiLevel (black and white) and Find And Replace (Set Transparent Color) have
    been seen to run. Find And Replace only chooses between its two shaders when about to draw,
    so effects now get to do that before being classified.
  - Any effect not otherwise handled was treated as `ArithmeticComposite`, which failed and
    put the context in error, losing everything drawn. Gaussian blur, directional blur and
    composite are now implemented, and an unknown effect draws its input with a `FIXME`.
    `Shadow` was rebuilt on the same passes.
  - A shader loaded on one device could be drawn on another, because a command list can be
    played back on another thread with its own device. The bytecode is now kept for this.
  - `d2d_affine_matrix` scaled translations by DPI/96 in pixel mode, moving effects by about
    a quarter of their offset. The logged offsets add up to the shape's true position only
    without the scaling. This is inferred from Office's behaviour, not from Windows.
- **On-screen strokes ignored their style.** `DrawGeometry` drew every dashed and dotted
  line solid, with flat ends and mitred corners, while PDF export was right. It affected
  shapes in Word, Excel and PowerPoint, thumbnails and slide shows. Dashes, start, end and
  dash caps, and round and bevel joins are now built from the flattened geometry. A
  translucent stroke at least 2 px wide merges into one fill, which also removes the dark
  blobs where it used to cover itself at corners. Hollow figures no longer go through the
  fill's quadratic crossing search, which hung PowerPoint once a figure was made per dash.
  `FIXED` strokes divided by `m11`, which is zero for a quarter turn; they now use the
  transform's scale, and `HAIRLINE` is honoured. Cost: 49.5 ms per slide switch against
  36.7 ms on a slide of 200 shapes, about 64 microseconds a shape.
- **Shrunken pictures showed false patterns.** WIC's `BitmapScaler` implemented only nearest
  neighbour and fell back to it for every other mode. Linear, Cubic, Fant and
  HighQualityCubic are now filtered, widening the filter when shrinking, and premultiplying
  straight alpha so that transparent edges do not darken. This drew the slide thumbnails.
  The main canvas samples through Direct2D with no mip chain and `MaxLOD` 0, so static
  bitmaps drawn below 80% now get a mip chain, made when first needed. The sampler cache was
  indexed by the mode modulo 2, so cubic and anisotropic shared a slot with nearest
  neighbour and whichever came first set the filter for both. A zone plate now fades to grey
  as it should, with only very faint rings left. Bitmaps used as render targets keep the
  old sampling, because they change with every draw into them.
- **A result nobody asked for leaked across processes.** `IDispatch_Invoke_Proxy`
  never released its local result when the caller passed none, keeping server objects
  alive. Calling `db.CreateQueryDef "Q", "..."` as a statement held the database open.
- **Type libraries mixed pointer sizes.** 64-bit Office ships 32-bit-syskind
  libraries such as MSACC.OLB. Wine resolved their imports through the `win32`
  key, loading 32-bit stdole2 into 64-bit processes, and scaled `oVft` but not
  `cbSizeVft`. Base interfaces reported 28-byte vtables.
- **COM started `dllhost` for any class with an AppID,** even without a
  `DllSurrogate` value. With the real registry in place this made PowerPoint's
  chart insertion fail; such classes now report `REGDB_E_CLASSNOTREG`.
- **A stray box floated over Outlook and OneNote:** Wine's standalone tray window.
  It is hidden (`ShowSystray=0`). Tray icons are therefore not shown at all.
  `winemenubuilder` is disabled so Office cannot add Wine entries to the
  application menu.

### Results on this build

| Test | Result |
| --- | --- |
| Office suite (Word, Excel, PowerPoint), latest 10 runs | 10 clean; 21 of 174 earlier runs hit the Excel crash below, with all checks passing |
| Excel functional test with network, `Quit` then exit, after the peek fix | 70 of 70 exited; 69 within 2 s, one in 11 s |
| Dashes, caps and joins compared with PDF export, PowerPoint | match, as do thumbnails and a slide show |
| Dashed shapes and shrunken pictures, Word and Excel | draw correctly |
| Effects deck (fills, shadow, glow, soft edge, reflection, bevel, 3D, WordArt, text effects, table, SmartArt, chart) in a slide show, compared with PDF export | match by eye, apart from the items under Direct2D below |
| Shadow, glow, soft edge and reflection in Word and Excel | draw correctly |
| Effects, dashed outlines and pictures in Publisher, compared with its PDF export | match; a bevel set by script did not take in either |
| JPEG, BMP, GIF, TIFF, PNG with alpha and SVG pictures, compared with PDF export | match by eye |
| Excel: data bars, colour scales, icon sets, sparklines, cell patterns and borders, 16 chart types | draw correctly by eye |
| Word: text formatting, lists, table styles and borders, rotated cell text, equation, pictures, shapes, WordArt, compared with PDF export | match by eye |
| 41 slide transitions with entrance animations in a live slide show | no fault or hang, show reached the end |
| 7 of those transitions sampled at about 49 fps, including Cube, Origami, Vortex and Morph | 30 to 60 distinct in-between frames each, so they animate |
| Picture formatting in a slide show compared with PDF export: grayscale, black and white, washout, brightness, contrast, crop, and 16 artistic effects; Set Transparent Color on a coloured background | match by eye, no faults |
| Ribbon tabs clicked, Word and Excel | 8 tabs seen drawn correctly in each, no faults; Help was not reached in either. The ribbon first changes about 0.12 s after the click |
| VBA macro in Excel and Word | runs and returns the right value |
| Outlook object model (`tests/functional/outlook.vbs`) | 27 of 27 |
| OneNote API (`tests/onenote-api.c`) | 9 of 10; `FindPages` fails, though search in the app finds and highlights text |
| Publisher object model | 17 of 17; the client then hangs, see below |
| Access object model (`tests/functional/access.vbs`) | 41 of 43; XML export and compact after the full run fail, see below |
| Access Create: Form, Report, Blank Form, Blank Report, Form Design, Report Design, Table, Query Design, Macro, Module | all open |
| Outlook Calendar: Week, Month with scrolling, Schedule View | draw correctly |
| Slide show entry and exit, 56 fps capture on a dark deck | no white frame |
| Start to a responsive window, warm, isolated session | 3.4 s for each app tried; 3.7-4.9 s before |

Not run: Wine's `oleaut32` conformance tests (they need generated test libraries
that the overlay build disables). No Windows baseline exists, so performance
parity with Windows remains unmeasured.

### Still open

- **Access:**
  - `ExportXML` fails (0x7B2C). Access reaches it through `MSCDM.DLL`, which needs
    Windows's MSDataShape provider and asks it for a private, undocumented
    interface, `{e6b53f52-c260-11d0-ad71-00c04fc29863}`. Wine has neither. Other
    uses of `MSCDM.DLL` probably fail the same way; only `ExportXML` was tested.
  - Intermittent abort at `CloseCurrentDatabase` after a `TransferSpreadsheet` import:
    3 of the last 128 scripted runs failed, 1 of them seen as this abort and 2 with the
    failure type not recorded. A lookup in a global registry used from 446 call sites
    (`MSACCESS.EXE+0x36e0`) finds no entry, Office asserts with tag `0x30303030`, and
    Access terminates. The cause is not known. Not tried in the UI.
  - `DBEngine.CompactDatabase` reports the file in use once `CurrentProject.Connection`
    has been used in that session, even after closing the connection and the database
    and waiting 20 s. `RunCommand acCmdCompactDatabase` reports no error either way, but
    the file did not shrink, so it is not shown to work. Merely reading
    `CurrentProject.Connection` is enough to cause it; without that, compact works. `MSACCESS.EXE`
    still has the database open after `CloseCurrentDatabase`. The wrapper is not the holder: the
    ADO connection reaches a reference count of zero and is destroyed, and having it uninitialize
    the data source too made no difference. So the hold is inside the database engine Access
    created. Whether Windows behaves the same is unknown.
  - Split Form, Multiple Items and Labels have not been opened: they are in menus
    the test helper did not open.
- **Direct2D:** shadows are missing from PowerPoint's slide thumbnails, though the canvas and
  slide shows draw them, and Publisher's thumbnails show them. Office issues no Shadow effect
  for thumbnail content, so it is Office's own choice, and whether Windows does the same is
  not known. A gradient with transparency looks lighter on screen than in PDF export, and
  which is right has not been established. Effects were only tried in PowerPoint, Word and
  Excel. Office's Recolor, Tint, HLS, RGBtoHLS and LegacyOverlayBlend effects have not been
  seen to run. `GFX.DLL` also refers to built-in effects not implemented here, including Blend,
  Border, Crop, Flood, Morphology, Tile, Turbulence and the transfer and lighting effects. None
  was reached in these tests; one that is would draw its input unchanged with a `FIXME`.
  Cubic modes on the main canvas are trilinear over box filtered mips, which
  is softer than Windows's high quality cubic and has not been compared with it. A closed
  dashed figure does not join its last dash to its first. `DrawSpriteBatch` is unimplemented
  for bitmap targets, and `CreateSvgDocument` does not parse streams; the effect of neither
  has been seen.
- **Excel stuck in `user_lock` at exit, seen once:** in one of the 4 rounds before the peek
  fix, Excel's main thread was blocked on win32u's user mutex in `user_destroy_window`, under
  the loader lock, with its other Wine threads gone. Wine ends other threads before
  `DllMain` detach, so a thread ended while holding that mutex would explain it, but its
  owner was not read and this is unproven. It did not recur in 70 rounds, which does not
  show it is fixed.
- **Outlook:** memory still grows by about 5 MB a round while switching modules, in Wine's own
  heap and slowing over time, which may be caching. File descriptors grow by about 9 a round,
  mostly `ntsync` handles; what holds them was not traced. Its `iterate` time in the functional
  test rose from 8.7 s to 15.5 s across recent runs, probably because each run adds 200 items
  to the same test mailbox, though that was not checked separately. The People peek card opens at the top of the
  window, over the ribbon, which may or may not match Windows. Scripted access shows
  security prompts because no antivirus is reported. A real account has not been tried,
  by choice.
- **Sign-in:** the code for personal accounts (`login.live.com`) is written but has
  never run end to end: it needs a personal account. The embedded page runs on
  Gecko 2.47 and draws its placeholder twice. Installing WebView2 (works, 69 s) did
  not change this page, so setup does not install it.
- **Publisher** titles itself "Unlicensed Product" and asks to sign in although
  Word is licensed for the same account. The cached licence is the same for both
  (`O365ProPlusRetail`, `Provisioned`), Publisher does not reach `sppc` for this, and
  no retirement marker was found in `MSPUB.EXE`, the cached rules or the registry, so
  the decision is made inside Office or by its service. Microsoft's support pages say Microsoft
  365 subscribers lose Publisher after October 2026, which fits, though nothing
  here proves it is the cause. It still created, edited and saved in the tests. It
  is not worked around. After `Quit` by automation `MSPUB.EXE` never exits: its main
  thread waits on a lock while a worker sits in an infinite wait on an event inside `mso98`,
  and the client waits for both. Nothing shows what should set that event, so the cause is not
  known. Closing its window exits in about 5 s.
- **OneNote:** `{9e175b8b-f52a-11d8-b9a5-505054503030}`, the class `FindPages` fails to create,
  is from memory the OLE DB provider of Windows Search, which Wine does not have. That is not
  confirmed here. If so, fixing it means implementing a search index, not a small stub. The
  offline first-run dialog's "Continue Anyway" button exists and
  works when activated, but did not appear in one screenshot; not checked further.
  `FindPages` returns `hrInvalidQuery` (0x80042019) after failing to create the
  unregistered class `{9e175b8b-f52a-11d8-b9a5-505054503030}`. That looks like Windows
  Search's provider, but nothing here confirms the name. Search in the app works.
  Killing OneNote can make its next start show "We couldn't start OneNote", and
  `tests/functional/run.py` ends with a kill, so it may need "Start Normally" first.
- **Word, Excel and PowerPoint:** `Quit` left a process running past 15 s in 2 of 60
  runs before the shared object fix and 0 of 24 after, then in 1 of the 10 suite runs before
  the peek fix and 0 of the 10 after. The peek fix has a proven mechanism for Excel. Whether
  it accounts for all of these is not established: the earlier stuck processes were not
  inspected, and one other cause is listed above under `user_lock`.
- **Chart editing through the UI:** 1 of 44 rounds failed after Alt+F4, with Excel's save prompt
  up and the input helper reporting that Excel was not in the foreground. The edit itself was
  right. Whether a modal dialog can really fail to come forward, or only the helper's check
  raced, is not known.
- Bulk cross-process COM is slow: about 2.5 ms per call (14,000 calls in 35 s).
  In-process VBA is not affected.
- Wine's VBScript releases temporaries mid-expression, which invalidates chains
  like `db.OpenRecordset(q).Fields(0).Value`. Office's VBA does not use it.

## Open: Excel crash after an embedded chart's workbook closes

**4 November: cause found; it is the test racing Excel.** After the chart data is edited,
Excel notifies PowerPoint from its idle loop (`ChDataSink` method 81, about 120 ms while
PowerPoint reads the data back). The test's `Workbook.Close` and `Release` calls arrive
during that outgoing call. Excel's message filter accepts them (it only puts calls off
while its own busy counters are set), so they free the workbook's state under the
notification, which then writes into it. Found with a gdb watchpoint on the freed pointer
and COM traces. A person closes the data window on Excel's own thread, so this needs an
outside automation client. `office-functional.c` now waits a second before `Close`:
0 crashes in 40 PowerPoint rounds (was 8 of 40), then 40 of 40 again and 10 of 10
full suite rounds. One earlier round hung after `Close`; it did not come back in the next
90 rounds, and no call was put off in any of them, so it is not the combase change below.

Two COM bugs found on the way are fixed in combase, though neither caused this crash.
Message filters were told a call was `CALLTYPE_TOPLEVEL` while the thread waited for
its own outgoing call: Wine counted incoming calls, not outgoing ones. And a filter's
`SERVERCALL_RETRYLATER` was ignored, so the call ran at once. Such calls are now held and
run again when the outgoing call returns or after 100 ms, as a retrying caller would see,
and fail with `RPC_E_SERVERCALL_RETRYLATER` after 30 s. Excel's filter answers that while
it is busy. `tests/com-message-filter.c` checks both (7 of 7; the old combase fails 5).

**3 November:** back, at about the old rate: 3 of 10 suite rounds, then 1 of 20 and 1 of 20
PowerPoint-only rounds, same write to NULL+0x8c at `EXCEL.EXE+0xe02c6a`. It is not the day's
new user32 and uxtheme functions: with those removed it was 3 of 30. Not the printer
either: 1 of 20 with the fallback printer instead of a CUPS one. And not the new
`UiaDisconnectAllProviders`, which PowerPoint never calls in this step. All of these runs
came after Wine updated the test prefix, and the clean runs before it did not. That fits
the update, but does not prove it. The faulting code takes a per-thread context
(`[TLS+0x130]`), then its object at `+0x3e0`, and stores several fields into it after that
object has gone.

**Later on 2 November:** not seen in the last 60 scripted suite runs, whose logs record exceptions
from the chart step. At the old rate of 12%, 60 clean runs would happen by chance about 0.05% of
the time, so the rate has dropped. What changed it is not known, so it is not shown to be cured.

**2 November:** now the most frequent failure: 21 of 174 scripted suite runs (12%).
Whether the day's fixes changed the rate was not measured. The chart edit through the
desktop UI (`tests/embedded-chart-ui.py`), as a person does it, crashed in 0 of 24 runs,
though with a 12% rate that sample could still miss it about 5% of the time.

Excel is running a deferred work item (flag at `+0x128`) from its main message loop
after `[context+0x130]+0x3e0` has been cleared, with no Wine frames in the chain. There
is no Windows trace to compare with, so what shifts the order is still unknown.

PowerPoint's functional step (insert a chart, open its data in Excel's
chart data window, edit a cell, `Workbook.Close`) crashed Excel in 1 of 15
isolated repeats with the packaged runner, and three times in today's
batteries: a write to NULL+0x8c at `EXCEL.EXE+0xe02c6a` on Excel's main
thread, a few hundred milliseconds after the close, while the embedding
Excel process shuts down. There are no Wine frames on the stack; the code
loads a global state object, reads its pointer at +0x3e0 (already NULL) and
writes through it, i.e. Excel's own teardown races with work still queued.
PowerPoint is unaffected (all its checks pass, the edited data survives a
reopen), and with Wine's crash debugger disabled nothing is shown, but Excel
records an unclean exit, so its next start can ask about safe mode. Closing
the chart editor through its window (the embedded chart UI test) has not
crashed. Which Wine behaviour shifts the timing is not known yet.

## 26 October evening: distribution packages and the one-line installer

- `packaging/build-release.sh` builds a portable runner in Ubuntu 24.04
  (glibc 2.39; the Soda base itself needs 2.38) and packages it as `.deb`,
  `.rpm` and Arch packages with nfpm, a tarball, an AUR `tuxoffice-bin`
  PKGBUILD/.SRCINFO (identical to `makepkg --printsrcinfo`) and SHA256SUMS.
  `.github/workflows/release.yml` publishes them for version tags.
- The release build fails if a changed module was not built or lost a
  feature: the first container build had no Wayland driver at all
  (Ubuntu ships xkbregistry separately), which the old overlay would have
  hidden by keeping Soda's copy.
- The packaged runner drops Soda's legacy 32-bit Unix loader: a bare Arch
  container could not create a Wine environment without 32-bit glibc. With
  WoW64, 32-bit and 64-bit programs run and no 32-bit libraries are needed.
  Wine's ntdll.so also needs libunwind, now a dependency.
- The container-built runner passes the suite, Excel cells, PowerPoint
  ribbon, embedded chart and multi-app tests on this desktop. One battery
  hit the known intermittent Excel crash (EXCEL.EXE+0xe02c6a); two reruns
  passed.
- `install.sh` (curl | bash): checks the system, installs the package with
  apt, dnf, zypper or pacman, or the tarball into ~/.local (offering to
  install missing tools and libraries), verifies SHA256SUMS, then offers to
  set up TuxOffice and install Microsoft 365. Menus work when the script
  arrives on standard input (tested under a pseudo-terminal).
- End to end: `install.sh --user --office` from the release tarball in an
  empty home (inside the isolated session, Office payload seeded from the
  cache) finished in 5 minutes: setup, Office's 32-bit Click-to-Run setup
  under WoW64, desktop entries; `doctor` reports all seven apps and Word
  opens to "Sign in to get started" with one sign-in prompt on top. It also
  found that without a terminal the installer tried `sudo` for a missing
  `cabextract` and stopped; it now only reports missing requirements then.
- `packaging/test-packages.sh` installs, checks and uninstalls the packages
  in clean Ubuntu 24.04, Debian 13, Fedora 42, openSUSE Tumbleweed and Arch
  containers as a normal user with sudo. All five pass: install through
  install.sh, launcher and runner found, a Wine environment created with
  32-bit and 64-bit programs running, uninstall, and a per-user install.

## Installed 26 October 17:20: fresh install, owned windows, sign-in prompt, file chooser

Backups: `recovery-backups/owners-signin-dialogs-20261026-172038/`. The
launcher and `lib/c2rcomponents.py` changes take effect directly.


A complete `setup` + `install` from an empty data home (inside the isolated
session, downloads seeded from the existing cache) found:

- **`install` hung after Click-to-Run finished.** The Installer component
  repair waited for `wineserver -w` so that system.reg was on disk, but the
  Click-to-Run service setup starts never exits. The repair now reads the
  live registry with `wine reg export HKLM\Software` (`lib/c2rcomponents.py`
  takes the export as a third argument). With the service running the repair
  took 3 s and registered the same 1575 components as the live prefix.
- **Owned windows went behind their owner.** winewayland never told the
  compositor about window ownership, so clicking Word while its modal Font
  dialog was open raised Word over the dialog and Word looked frozen. Owned
  toplevels now get `xdg_toplevel_set_parent` to their owner's toplevel;
  the Font dialog stays above Word after the same click.
- **Sign-in prompts: duplicated and hidden.** At first start Word asked for
  tokens on two threads; each showed its own device-code prompt with a
  different code, both behind Office's "Sign in to set up Office" dialog.
  One interactive sign-in now runs at a time per process (later requests
  re-check the token cache, or are declined if the user declined), and the
  prompt keeps itself owned by the window in front, so it stays above
  Office's dialog. Cancelling it shows no second prompt; "Sign in or create
  account" then opens Office's own sign-in page normally.
- First start after install reaches "Sign in to get started with Word";
  `doctor` reports all seven apps; desktop entries are written. The embedded
  sign-in page draws its email placeholder twice (Wine's Gecko engine).
- Battery on this build: all steps passed in a rerun; one earlier run had
  an Excel null-pointer crash (EXCEL.EXE+0xe02c6a) during the PowerPoint
  suite step, followed by an Excel start that did not become ready and 3
  blank PowerPoint ribbon frames. The suite then passed 3 of 3 on both this
  build and the previous runner, so it is intermittent and not attributed.
  Dialog audit, OneNote and Outlook (offline) look as before.

## File chooser left open, UI font check (installed 17:20 with the above)

- If Office crashed or was killed while the desktop file chooser was open,
  the chooser stayed on the desktop (its helper waited on the portal
  forever; four such dialogs had piled up in the test session). Wine's spawn
  detaches the helper, so comdlg32 now passes Office's Unix PID
  (`--parent`, from ProcessWineUnixPid); the helper watches it with a pidfd
  and, when it exits or the helper gets SIGTERM/SIGINT/SIGHUP, closes the
  portal request (KDE's portal keeps the dialog of a vanished client) and
  exits. Tested: killing Word with Save As open removes the dialog and the
  helper within 2 s; Save As and Open still round-trip in all three apps.
- `office-ui.exe fonts` meant to keep Wine's UI fonts until a real Segoe UI
  is installed, but `GetTextFaceW` reports the requested name when the
  Segoe UI → Selawik substitute supplies the font, so fresh setups set the
  menus to Selawik and warned "UI font setup failed". It now reads the full
  face name from the font file (outline metrics; Office's Segoe UI Semilight
  also has the family name Segoe UI), keeps the defaults until regular
  Segoe UI or Segoe UI Variable is installed, and sets and checks that face.
  Fresh prefix: "Segoe UI resolves to Selawik", defaults kept, no warning;
  prefix with Segoe UI: applied as before.

## Checks 26 October ~15:30: dialogs, images on the clipboard, Outlook

- Dialog audit on the installed runner: Word Font, Find and Replace,
  Paragraph; Excel Format Cells, Find and Replace, Insert Function;
  PowerPoint Font and Insert Hyperlink all open with crisp text at 120 DPI
  and Windows 11 captions. Save As and Open go to the desktop file chooser.
  Current PowerPoint opens Find and Replace as a task pane, so the audit now
  selects a shape and opens Font (Ctrl+T) and Insert Hyperlink (Ctrl+K);
  an audit entry can be a list of typer commands.
- Images on the clipboard: a 300x200 image copied in a native Wayland (Qt)
  app pastes into PowerPoint as a picture; copying that picture offers
  image/png, image/jpeg, image/gif and image/svg+xml to Linux apps, and Qt
  reads it back with the right colour.
- Outlook (offline copy) started 8 of 8 times; with the 8 logged starts
  before, 16 in a row without "Cannot start Microsoft Outlook".
- Start until the window answers, opening a document (isolated session):
  Word 3.9–4.9 s, Excel 3.7–3.9 s, PowerPoint 4.1–4.4 s. One PowerPoint start
  stopped at a window titled "Microsoft PowerPoint" (likely a prompt after the
  previous run was killed); 0 of 3 repeats, so its text is not known.

## Installed 26 October 15:00: restoring a window maximized from KDE

Backups: `recovery-backups/kde-restore-size-20261026-150004/`.


- Once KDE had maximized an Office window (Meta+PgUp, double click in KDE's
  window menu, a tiling shortcut), un-maximizing it from KDE left it at the
  maximized size, only no longer maximized. Office's own restore button then
  did nothing either, and the frame shadow was missing on every edge.
  winewayland ignored the size of a configure without a maximized,
  fullscreen or tiled state; it now uses it when the compositor takes a
  window that Wine still has maximized or fullscreen out of that state. A
  restore made by the application itself keeps its own size.
- `tests/typer.c` has a `restore` command (SW_RESTORE). A state sequence
  (Word restored to 1300x800 by Win32, then KDE maximize/unmaximize, Win32
  maximize, KDE unmaximize, KDE maximize, Win32 restore): previous runner
  stays 2048x1280 after every restore; candidate returns to 1300x800 with the
  shadow on all edges each time. Shadow resize trials (8 per app, starting
  from KDE un-maximize) pass for Word, Excel and PowerPoint; before, the
  first trial failed in each. Slide show enters and leaves full screen.

## Installed 26 October 13:51: child windows clipped to the window, chain engine race

Backups: `recovery-backups/child-crop-chain-lock-20261026-135129/`.

- Ribbon collapse/expand in a normal (not maximized) window painted parts of
  the document view, scroll bars or panes below the window for a few frames.
  Office moves those GPU child windows partly or wholly outside their parent
  before resizing them; Windows clips children to the parent, Wayland
  subsurfaces are not clipped. winewayland now crops a client subsurface to
  the window with a viewport source, both at presents (win32u reports the
  size of the image being presented) and on window changes, where the crop is
  kept inside both the current and previous image so it can never leave the
  attached buffer. A child entirely outside the window is reduced to one
  pixel inside it (a subsurface can't be hidden without taking its buffer away
  from Vulkan). On-screen test (strip 3 px below a 1600x1000 window, four
  Ctrl+F1 toggles, about 1100 captures): Word 15–19 → 0–1 frames, Excel 13 →
  0–1, PowerPoint 16 → 1. No Wayland protocol errors.
- crypt32: threads verifying their first certificate chain at the same time
  each built a default chain engine and freed the extra ones; that free
  crashed PowerPoint once at startup (access violation in `Collection_release`
  from wininet). Default engine creation is now serialised. crypt32 conformance
  tests unchanged (chain 2 and protectdata 2 failures as before).
- Battery on the candidate: suite, Excel cells, PowerPoint ribbon, scatter x3,
  embedded chart UI, multi-app, scroll comparison all pass. Word ribbon clicks
  failed twice inside full batteries (the tab clicks were sent and ignored)
  and passed 10 of 10 standalone and after the PowerPoint step on both the
  candidate and the previous runner; treated as a harness flake for now.
  Later: 0 failures in 11 more runs in battery order (including after Word
  was left restored), so it is rare and not reproduced on demand. One
  PowerPoint ribbon trial showed two blank frames while the Design tab's
  theme gallery loaded; 0 in 18 later trials on either runner.

## Installed 26 October 10:15: launch focus and feedback

Backups: `recovery-backups/activation-upgrade-20261026-101534/`.

Plasma hands an application it launches an `XDG_ACTIVATION_TOKEN`; Wine's
Wayland driver ignored it, so with focus stealing prevention a document
opened from Dolphin could come up behind the current window. The first
toplevel of a process now activates itself with that token (tokens are
single-use). The generated desktop entries now have `StartupNotify=true`, so
Plasma shows launch feedback during Office's start; `tuxoffice integrate`
was rerun to update the installed entries. Tested in the isolated session
with a dummy token (used once, Word starts normally); a real token needs a
desktop launch. Documents with spaces and non-ASCII names open from a path
and from a `file://` URI.

`tests/isolated-run.py` sets `TUXOFFICE_THEME=light` by default: the
isolated portal reports the desktop's dark preference, and the screen checks
compare colours.

## Fixed 26 October 12:55: Access "Automatic configuration ... has failed"

Access showed this warning at every start. Traced with winedbg from the
alert back to MSACCESS.EXE+0x522f80: it checks that `Access.Application\CurVer`
names version 16 and that the key
`HKLM\Software\Microsoft\Office\16.0\Access\NoRepairNeeded` exists; without
the key it tries to reconfigure itself, a Click-to-Run feature check stops
that, and it shows the warning. All the registrations it would make are
present, so `configure_installer_components` (setup, post-install and
`tuxoffice repair`) now creates the key. Verified in the isolated prefix:
Access opens straight to its start page. Applied to the live prefix
(registry backup in `recovery-backups/access-norepair-20261026-125503/`).

## Launcher 26 October ~10:00: Office follows the desktop's light/dark theme

Office's default theme ("Use system setting") follows Windows' app theme
(`AppsUseLightTheme`, which Wine's `UISettings` reads). `tuxoffice run` now
sets it from the desktop's preference (freedesktop appearance portal
`color-scheme`: Plasma's Breeze Dark reports "prefer dark"), writing the
registry only when the preference changes. `TUXOFFICE_THEME=light|dark`
overrides it; a theme chosen in Office's own options still wins. Verified in
the isolated session: dark and light ribbons as expected. Dialogs drawn by
Wine stay light, as Office's classic dialogs do on Windows.

## Installed 26 October 09:44: drag and drop from Linux applications

Backups: `recovery-backups/dnd-upgrade-20261026-094440/`.

Wine's Wayland driver ignored drags entirely (empty `wl_data_device` enter,
motion and drop handlers): files dragged from Dolphin onto Word, Excel or
PowerPoint did nothing. It now reads the offered data at enter (files from
`text/uri-list` as CF_HDROP; otherwise text, HTML, RTF and images, with a
2 s limit for a silent source), hands it to Wine's drag-drop calls (user32
finds the OLE drop target or the WS_EX_ACCEPTFILES fallback), reports the
target's effect to the compositor on each motion, and drops. Verified in the
isolated session with a native Qt drag source: Word opened the dropped .docx
and the source saw a completed copy. Drags out of Wine to Linux applications
are not implemented. The clipboard now also maps `text/uri-list` to CF_HDROP
(files copied in Dolphin can be pasted where Office accepts files, and the
reverse).

## Installed 26 October 09:35: clipboard between Office and Linux apps

Backups: `recovery-backups/clipboard-upgrade-20261026-093553/`.

Tested in the isolated session with a native Qt (PySide6) Wayland peer and
compositor-level input (Wayland only accepts clipboard changes tied to a real
input event, so input injected inside Wine cannot set the selection; a real
Ctrl+C in Office can):

- Word → Linux: text arrived with a trailing NUL character; Word's
  clipboard memory is longer than its string. Export now stops at the first
  null.
- HTML: Wine offered only plain text and RTF, so formatted text pasted into
  browsers or LibreOffice lost its formatting. `text/html` now maps to
  Windows' "HTML Format" in both directions; export uses the whole document
  (StartHTML..EndHTML) because Office keeps its styles in the head. Verified:
  a Linux app receives Word's 38 KB HTML with bold, and Word pastes HTML from
  a Linux app.
- Plain `text/plain` (UTF-8) is offered and accepted besides
  `text/plain;charset=utf-8`.
- KWin does not offer `zwlr_data_control_manager_v1` to Wine, so the
  clipboard follows the focused window (Wine's `wl_data_device` path): normal
  copy and paste work; changes made while Office is not focused are seen when
  it next gets focus.

`tests/office-flicker.py` now resets Office's remembered collapsed ribbon
(`Common\Toolbars\<App>\QuickAccessToolbarStyle`) before each run; a lost
toggle in a collapse run had left it collapsed and made later ribbon tests
fail on both runners.

## Checks 26 October ~09:00: performance, startup, other apps

- Scrolling (isolated session, 3 rounds each): at 50 ms input Word 18.5,
  Excel 19.3, PowerPoint 23.1 visible updates/s (input rate 20/s), first
  update 21-33 ms, longest gap 108-156 ms. At 16 ms input Word 40.2, Excel
  45.5, PowerPoint 42.5 updates/s, p95 gap 31-35 ms: unchanged from the best
  earlier figures.
- Startup to a responsive window with a document: Word 4.0 s, Excel 3.8 s,
  PowerPoint 4.2 s; Wine itself starts in 0.6 s cold, 0.1 s warm. Word uses
  2.2 s of CPU and the wineserver 0.9 s meanwhile. Sampling Word's threads
  every 20 ms shows a 1.0 s stretch (about 1.75-2.75 s) where its main thread
  waits in a native futex and no thread of the process runs: a wait for the
  compositor, which in the nested test KWin also stalls screenshots for up to
  a second without Office. Restricting EGL to Mesa changed nothing (Vulkan is
  already Intel-only there). Startup on the real desktop is probably about
  1 s shorter; it was not measured there.
- Idle CPU: Excel and PowerPoint 27 ms/s for all Wine processes; Word 0-7
  ms/s with a small document. With a 26,000-word document Word works about
  35 s after opening (background pagination and proofing, ~730 ms/s), then
  2 ms/s. The launcher no longer
  starts `winepath` (about 0.5 s) to convert document paths; it maps them to
  `C:` (inside the prefix) or `Z:` itself, falling back to `winepath` when the
  prefix's drives are not the standard ones. The saving mostly moves into
  Wine's own startup.
- PowerPoint slide show (F5): full screen, letterboxed correctly, advances and
  returns with Escape. OneNote (offline copy of the live prefix) shows its
  notebook with the Windows 11 captions and a visible caret.
- Outlook (offline copy): normally reaches the account setup; 3 of 11 starts
  showed "Cannot start Microsoft Outlook." and 8 later starts with logging did
  not, so the cause is not known; it may be specific to running without a
  network.
- Ribbon collapse (Ctrl+F1): Word grows the document view before moving it,
  for many frames, so the GPU child reaches about 94 px below the window
  (Windows clips child windows to their parent). Fixed at 13:51 (see above).

## Installed 26 October 08:21: Office startup crash in the root certificate import

Backups: `recovery-backups/root-certs-upgrade-20261026-082124/`.

The remaining watchdog/startup crash (Excel failed to start twice in one
battery; about one multi-app run in six) was always the same thread: wininet
→ `CRYPT_CreateChainEngine` → system Root store → crypt32's
`sync_trusted_roots_from_known_locations` → `RegCloseKey(import_key)` →
App-V's `NtClose` hook releasing a freed tracking object. Every process
re-ran that import: one host certificate ("e-Szigno TLS Root CA 2023") fails
chain validation, is never recorded, and so looked new each time, making each
Office process build a chain engine and hold
`HKLM\Software\Wine\HostImportedCertificates` open for writing under App-V.

- crypt32 now reads the host certificates once, records a digest of the set
  after an import, and returns early when it is unchanged, without opening
  any key for writing (Root store open 55 → 11 ms). Rejected certificates are
  checked again only when the host's set changes.
- The launcher runs `share/tuxoffice/root-certs.exe` (`lib/root-certs.c`)
  whenever the host's CA bundle or the helper changes, so even that one
  import happens outside Office.
- Wine's crypt32 tests (15 suites) give the same results as before; the
  overlay now carries crypt32 built from source (GnuTLS enabled).

After the change: six multi-app runs, Excel cells and three scatter runs
without any fault; suite, chart and spelling tests pass.

## Installed 26 October 01:47: desktop file chooser for Open and Save As

Backups: `recovery-backups/desktop-file-dialog-upgrade-20261026-014743/`.

Office's Open, Save As and Browse dialogs (the common item dialog,
`IFileDialog::Show`; Office also adds a Tools menu and file type
callbacks) now show the desktop's own file chooser through
xdg-desktop-portal: on Plasma the KDE dialog with Dolphin's places, on
GNOME the GTK one. Any Linux folder can be used.

- `lib/file-dialog.c` (`bin/tuxoffice-file-dialog` in the runner, built by
  `runner/build.sh` with libsystemd's sd-bus) calls
  `org.freedesktop.portal.FileChooser` with the title, accept label, name,
  folder and Office's filters, and writes the answer to a file.
- comdlg32 runs it with `__wine_unix_spawnvp` when `TUXOFFICE_FILE_DIALOG`
  names it (the launcher sets it; `TUXOFFICE_FILE_DIALOG=wine` keeps Wine's
  dialog), keeps pumping messages with the owner disabled, then builds the
  results, file type index, `OnTypeChange` and `OnFileOk` as its own dialog
  does. If `OnFileOk` refuses the choice the chooser reopens. Without a
  portal it falls back to Wine's dialog.
- Linux paths come back as `Z:\...` (or `C:\...` inside the prefix). Inside
  Office, App-V hooks the file calls `wine_get_unix_file_name` makes and it
  fails; comdlg32 uses ntdll's `wine_nt_to_unix_file_name` instead.
- When Office proposes a folder of the prefix's Windows profile
  (`drive_c/users/NAME/Documents` and so on), the chooser opens at the
  matching Linux folder (`user-dirs.dirs`). Files saved there before remain in
  the prefix and can still be reached by browsing.
- Office offers several file types for `*.docx`; Plasma's dialog picks the
  default filter by its patterns, so repeats get a never-matching marker
  pattern (`*.tuxoffice-type-N`) and the right type is preselected.
- Not covered: the legacy `GetOpenFileName`/`GetSaveFileName` dialogs (Office
  does not use them for documents), Office's Tools menu (Save Options and
  similar) in the Save As dialog, and the dialog is not attached to the
  Office window as a Wayland child (Office's window is disabled while it is
  open).

Verified in the isolated session: Word, Excel and PowerPoint Save As into a
Linux folder outside the prefix (valid DOCX/XLSX/PPTX written) and Open of a
Linux file (`tests/file-dialog-probe.c` for the API; the app scripts drive
the KDE dialog with `tests/eis-type.py`). Suite and multi-app tests pass.

The isolated test session's D-Bus used to inherit the live desktop's
`WAYLAND_DISPLAY`, so services it activates (this portal) opened their
windows on the live desktop. The first chooser test did that briefly; it was
closed by killing the isolated bus's portal processes. `isolated-session.sh`
now starts that bus without any display and hands it the nested one.

## Installed 26 October 01:10: COM apartment race, message box Close

Backups: `recovery-backups/com-msgbox-upgrade-20261026-010952/`.

- **Excel/Word "hang" fail-fasts.** The intermittent `0xe0000002` crashes
  (about one multi-app run in three, on the old runner too) are Office's hang
  watchdog: the UI thread waits INFINITE (alertable) in an `mso.dll` wait
  helper and an APC from `mso30win32client` fails it fast. In the Excel case
  the thread that should have answered had crashed first in Wine's combase:
  `rpc_execute_call` dereferenced a NULL apartment. An apartment thread had
  called CoUninitialize while a COM call was still queued for its apartment
  window (kept alive by the RPC worker's reference), then pumped messages.
  Now CoUninitialize dispatches calls already queued for the STA (Windows
  documents this), and calls reaching a thread that left its apartment fail
  with RPC_E_DISCONNECTED. `tests/com-uninit-call.c` reproduces the queued
  case (hung forever before; S_OK now). Wine's ole32 `marshal` (1240 tests,
  0 failures) and `compobj` (same 19 pre-existing failures as the old runner)
  conformance tests match. Six multi-app runs afterwards: five clean, one
  Word watchdog fail-fast with a different trigger (below).
- **Remaining watchdog trigger (not fixed):** a wininet/crypt32 worker thread
  faults inside App-V's `NtClose` hook (`RegCloseKey` → App-V →
  heap trampoline → NULL call); the UI thread then waits forever. It is
  App-V-internal and intermittent. Separately, Wine's ntdll lacks
  `RtlEnumerateGenericTableAvl`, `RtlIsGenericTableEmptyAvl`,
  `RtlIsNameInExpression` and `NtQueryDirectoryFileEx`, which App-V
  resolves dynamically, and its whole AVL generic-table API is stubbed
  (`RtlInsertElementGenericTableAvl` even returns no pointer). Office did not
  call those stubs in a 30 s Word start (no FIXMEs), so they are not proven
  to matter.
- **Message boxes** now follow Windows: OK-only boxes return IDOK when closed
  or on Escape, Yes/No and Abort/Retry/Ignore boxes have a disabled Close
  button and ignore Escape (Wine returned IDCANCEL, which callers do not
  expect). `tests/msgbox-close.c` checks this.
- `tests/multi-app-smoke.py` clears Office's Resiliency keys first, so one
  crashed run no longer leaves the next one stuck at a safe-mode prompt.

Battery on the installed build: suite, Excel cells, PowerPoint ribbon,
spelling card and embedded chart passed; the Word ribbon-click test passed
on rerun after one 700 ms ping timeout (idle message wait in the snapshot;
the known intermittent stall).

## Installed 25 October 21:18: Windows 11 caption buttons and frames

Office dialogs (Font, Find and Replace, Paragraph, Save As, message boxes)
use Wine's non-client drawing, which drew Windows 95 raised caption buttons
and 3D frame edges. When the prefix's visual style is active (ThemeActive,
which setup writes), win32u now draws what Windows 10/11 do:

- flat caption buttons 46 px wide at 96 DPI (58 px at 120), with thin
  antialiased close, minimize, maximize and restore glyphs; hit testing,
  caption text layout and drawing share one width;
- hover highlights (red close, grey others) from WM_NCMOUSEMOVE and
  non-client mouse tracking, and pressed states;
- a uniform one-pixel border instead of the raised edge, one-colour
  resizable frames and no caption separator line.

Classic drawing is unchanged without a visual style and for tool windows.
`tests/caption-buttons.c` checks the button widths, hover, leave and the
restore glyph; it passes, and Word's dialog audit shows the new captions.

Word typing was measured again with the capture area on the insertion line:
about one visible update per keystroke at 80 ms input spacing, first update
about 50 ms after the first key. The earlier poor result measured lines below
the insertion point, which change only when text wraps. Isolated captures
also pause for up to about one second with no Office process running (four
pauses over 200 ms in 20 s), so long gaps in isolated samples are capture
stalls, not Office.

## Installed 25 October ~21:00: Windows Installer components (Outlook starts)

Outlook, Access and Publisher were tested for the first time (Publisher and
Outlook on the offline reflinked copy of the live prefix).

- **Outlook failed with "Cannot start Microsoft Outlook."** Click-to-Run's
  App-V layer makes every component of its integration manifests visible to
  Windows Installer; under Wine only the 774 published ones exist, and 1,678
  of 1,742 manifest components were unknown to MSI. `lib/c2rcomponents.py`
  registers each manifest component whose key path exists (1,575; 103 have no
  key path in this installation) under the Click-to-Run product, in the form
  the published ones use. Wine's `MsiGetComponentPath` also treated registry
  key paths ("20:\\Licenses\\...") as files, so such components were always
  absent; `dlls/msi/msi.c` now checks the registry for them. After both,
  Outlook starts and shows its normal first-run account setup. Setup and
  post-install run the repair; `tuxoffice repair` reapplies it. Applied to
  the live prefix (registry backup in `recovery-backups/installer-repair-*`).
- **Access** shows "Automatic configuration of the current version of
  Microsoft Access has failed..." at every start, then works: a blank
  database was created and its table opened. The MSI queries Access makes now
  all succeed, and its COM, DAO and ACE OLE DB registrations are present; the
  failing check is not identified yet (no public symbols for MSACCESS.EXE,
  the message text is not stored uncompressed in any file).
  Later findings (isolated prefix): the warning is Access's own dialog
  (dialog procedure in MSACCESS.EXE at image offset 0x4EAC60), created right
  after `MsiQueryFeatureStateW(ACCESSFiles)`; that feature and every component
  Access queries just before resolve as installed locally (state 3). Linking
  Click-to-Run's virtual `Common Files\Microsoft Shared\Office16` into the
  real Common Files tree (where Office's own path lookups of
  `mso20win32client.dll` fail under Wine, since App-V's file redirection
  does not reach Wine's loader) did not remove it either. A relay trace once
  showed MSACCESS.EXE displaying "IOPL not enabled" (Windows' error 197 text)
  after that failed lookup; normal starts have not shown it.
  To stop Access asking about safe mode after a killed test run, delete
  `HKCU\Software\Microsoft\Office\16.0\Access\Resiliency`.
- **Publisher** opens behind "Sign in to get started with Publisher" in both
  prefixes; "Skip for now" is offered. Likely licensing (Publisher is being
  retired by Microsoft in October 2026); not investigated further.
- PowerPoint's Design-tab theme gallery is still sometimes blank for about
  two frames on its first visit (pre-existing, intermittent).

## Installed 25 October 20:22: ClearType, Windows UI look, OneNote caret

Installed (backups in `recovery-backups/cleartype-ui-upgrade-20261025-195938/`
and `recovery-backups/caret-upgrade-*`), after the full regression battery:

- GDI text follows the prefix's ClearType setting (see below); Microsoft
  Tahoma, Windows 11 caption colours and regular-weight Segoe UI applied to
  the live prefix with `tuxoffice ui`.
- **OneNote caret.** OneNote draws its caret as a white nine-grid image with
  CompositeMode DestinationInvert. Only solid colours were inverted, so the
  white caret was drawn white on white. Image brushes in DestinationInvert
  are now drawn with their colours inverted (alpha kept), exact over white and
  black like the colour case; the inverted bitmap is cached so redraws cost
  about 1-2 ms instead of 8 ms. OneNote also stopped blinking almost at once:
  Office reads `CaretTimeout`; setup now writes Windows' defaults
  (CaretTimeout 5000, CursorBlinkRate 530) and win32u implements
  SPI_GET/SETCARETTIMEOUT. Verified offline on a reflinked copy of the live
  prefix (network namespace, `~/.cache/tuxoffice-validation/iso-live`): the
  caret is visible and blinks; Word's caret still blinks.

## (Superseded) built but not installed (25 October ~17:15): text rendering and UI look

In the validation runner only (`~/.cache/tuxoffice-validation/home/runners`):

- win32u/font.c: when the prefix sets FontSmoothing, Windows' ClearType
  setting decides GDI antialiasing instead of the host fontconfig default
  (grayscale without subpixel order), so GDI text such as Office's context
  menus gets ClearType as on Windows. Verified with a GDI probe and the Excel
  context menu; the full regression battery has NOT been rerun yet.
- tuxoffice: `fonts tahoma` (Microsoft Tahoma from the checksum-pinned
  IELPKTH.CAB; bsdtar/7z/cabextract), `configure_windows_look` (Windows 11 light
  caption and highlight colours, ThemeActive), new `tuxoffice ui` command;
  lib/office-ui.c sets regular-weight Segoe UI 9pt for all non-client fonts
  and the icon title font. Applied to the isolated prefix only.

Findings: Excel's formula bar Consolas font is Excel's own
`UseMonospaceFontForAllFormulas` feature with the genuine Consolas. The Excel
start-page template thumbnails are raster images scaled for 125%. Word's
Font/Find dialogs and Save As are system-DPI aware at 120 DPI and render
sharp; their caption buttons are still Wine's classic style.

OneNote caret (open): reproduced offline with a reflinked copy of the live
prefix (`~/.cache/tuxoffice-validation/iso-live`, network namespace so nothing
syncs). Typing works but no caret appears. Its caret-like composition visuals
are 1px-wide sprites with surface brushes (and hidden 1x38 visuals); next step
is to find which visual is the caret and why it does not draw (surface brush
content or visibility toggling), as was done for Word's DestinationInvert caret.

## Installed 25 October 16:38 (shadow and rendering upgrades)

Two further runner updates are installed (backups and checksums in
`recovery-backups/shadow-move-upgrade-20261025-153549/` and
`recovery-backups/render-skip-upgrade-20261025-163801/`).

**Misplaced frame shadows after resizing with KDE's Meta+right-drag.** A
subsurface's position was only sent to the compositor with its next buffer.
During an edge resize Office moves the far-edge shadow strip without resizing
or repainting it (SetWindowPos with SWP_NOSIZE), so the strip stayed at the
old edge, e.g. 120 px away from the window. `WAYLAND_WindowPosChanged` now
applies a moved-only subsurface's position immediately; resizes keep the
existing path where position and new buffer arrive together. New test
`tests/shadow-resize.py` drives real interactive resizes through KWin's EIS
input (`tests/eis-input.c`, refuses to run outside the isolated session) over
a white backdrop (`tests/backdrop.qml`) and checks the shadow on all edges:
before 7 of 24 resizes misplaced a strip (every edge-only resize); after,
0 of 48 in Word and 0 of 16 each in Excel and PowerPoint.

**Composition rendering cost.** `uiperf` (now in microseconds) showed every
commit redrawing all composition targets: the unchanged ribbon cost 7.5 ms per
frame and the document view 9-10 ms, of which most visuals were words in the
prefetch band outside the view. Changes in `windows.ui/composition.c`:

- Each target keeps a snapshot of its rendering inputs (visual properties,
  child lists, color/surface/nine-grid brushes, inset clips, drop shadows,
  and a content version on drawing surfaces). An unchanged target keeps its
  last presented frame. Expressions, effects, gradients and geometric clips
  count as changing, so the shortcut can only redraw more, never less.
- A visual whose inset clip, transformed as Direct2D applies it, misses the
  target is skipped with its subtree; its drawing is confined to that clip.

A pixel comparison (`tests/render-compare.py`) of the same Word scroll
position renders identically apart from the file name and the per-session
avatar colour. Commit cost during fast Word scrolling fell from 17.5 to 6.3 ms.

Matched fast scrolling (isolated session, 360 wheel events at 16 ms, 3 rounds):

| App | Installed before | Now | First visible change |
| --- | ---: | ---: | --- |
| Word, 1000 paragraphs | 25.9 changes/s | 40.5 | 37 -> 23 ms |
| PowerPoint, 250 slides | 31.9 | 43.7 | 105 -> 47 ms |
| Excel, 50,000 rows | 34.0 | 35.4 | similar |

The full regression set passed on this build (suite 36/36, Excel cells,
Word and PowerPoint ribbons with 0 flash/blank frames, scatter 3/3, chart
editor, spelling card, three-app smoke test).

Still open: the GPU child resize race (about one oversized frame per ribbon
collapse/expand, measured with `office-flicker.py word collapse`), Excel's
scrolling, which does not go through this composition path, and no Windows
baseline.

## Installed 25 October 15:05 (tracker-thread upgrade)

The candidate runner is installed: GPU-child drawing fix plus the
InteractionTracker thread fix below. Previous runner:
`runners/tuxoffice-11.0-33-experimental-x86_64.previous-20261025-150545`;
record and checksums: `recovery-backups/tracker-thread-upgrade-20261025-150545/`.
Changed files: windows.ui.dll (both arches), winewayland.so, two rebuilt
helpers. Protocol 932 and DXVK unchanged; no prefix update needed. Running
Office processes keep the old code until restarted.

Validation in the isolated session (matched to the 2560x1600 1.25 panel):

- Functional suite: Word 11, Excel 17, PowerPoint 8 checks passed.
- Excel 120 cell entries (3 rounds): no flash frames, values saved.
- Recommended Charts scatter 3/3, PowerPoint chart edited in full Excel,
  spelling card suggestion applied and saved, three-app smoke test: passed.
- Word ribbon, clicked tabs, 45 changes: 0 flash frames (installed: 17).
- Word ribbon, fast keyboard, 300 changes: no crash, no flash frames.
- Fast Word scrolling (360 wheel events at 16 ms, 4 launches x 3 rounds):
  candidate 0 crashes; installed crashed in 4 of 4 launches
  (`DispatcherQueueTimerWinCompWin32::Stop` from
  `CompositorWinCompWin32::ThreadProc`, then Office's 0xe0000002).
- Scrolling at 50 ms spacing is equivalent between runners (Word ~18.3,
  Excel ~19.4, PowerPoint ~20.7 visible changes/s; both near the input rate).
  At 16 ms: Word 25-27, Excel ~34 changes/s on the candidate. The 50-slide
  PowerPoint fast run hit the deck end and is invalid; a 250-slide fixture is
  in `~/.cache/tuxoffice-validation/runs/iso-fixtures/` for the next run.

Not done: PowerPoint ribbon flicker rerun (fixture path bug in the batch),
GPU child resize race fix, Windows baseline for the 1 px Insert-tab shift.

## Word ribbon-switch layout failure (fixed, installed 25 October 15:05)

Cause, established with `tests/prefetch-transaction-guard.gdb`:
`AirSpace::BackEnd::PrefetchScope` (embedded in `ScrollingLayer` at +0x68)
keeps a pending-transaction pointer at +0x60. `Add`, `Remove`, `Update` and
`Moved` each save it, point it at a stack local, and restore it on exit, with
no lock. Office assumes these calls are serialized on the compositor thread.
Wine's `windows.ui` delivered `IInteractionTrackerOwner` callbacks
(`ValuesChanged`, `IdleStateEntered`, `InertiaStateEntered`) on thread-pool
threads. Office's `ScrollingLayerWinComp::CurrentViewportOffsetChanged` then
called `PrefetchScope::Moved` from a `wine_threadpool` thread while Word's UI
thread was inside `Moved`/`Update` on the same scope. An interleaved restore
wrote back a stale value (uninitialized heap text such as `0x7d003800310045`),
and the UI thread's next set insertion faulted. The guard recorded the
overlapping threads, their stacks, and then the bad set on the UI thread.

Fix (`dlls/windows.ui/composition.c`, `interactions.c`): a Compositor records
its creating thread's DispatcherQueue, as on Windows, and tracker owner
notifications are delivered in batches through that queue, keeping the
existing frame-notification coalescing. The thread pool is used only when no
queue exists. A new composition test checks that `ValuesChanged` is not
delivered before the compositor thread pumps messages and then runs on that
thread. It fails with the old DLL (callback on a pool thread) and passes now:
246 composition checks, 0 failures.

Word, candidate runner with this fix, guard attached: 300 ribbon changes,
zero overlapping scope transactions, no bad prefetch set, no crash. Before the
fix the same guard reported overlaps within the first rounds and the fault.

Test harness corrections found in the same work:

- The Alt+KeyTip ribbon benchmark often misses KeyTip mode and types the tab
  letters into the document ("nhpnhp…"). Earlier marker offsets of 27/55 px
  and late-round "flashes" were this text pushing the marker, not rendering
  faults. `office-flicker.py` now clicks tabs located through MSAA
  (`typer.exe ribbon-click-bench`); `TUXOFFICE_RIBBON_INPUT=keys` keeps the old
  method. The one-pixel page jitter must be re-measured with clicks.
- GUI stress runs take keyboard focus on the live desktop; typing elsewhere
  during a run can land in the test document.

### Isolated test session

GUI runs now use `tests/isolated-session.sh` (virtual KWin with its own D-Bus,
reflinked disposable prefix) and `tests/isolated-run.py`, so they do not take
over the user's desktop. Three corrections make it match the live session:

- `kwin_wayland --virtual` multiplies the mode by `--scale` and leaves the
  output at scale 1. The script now asks for 2048x1280 logical and applies
  1.25 through `kscreen-doctor` on `Virtual-0`: 2560x1600 physical at 1.25,
  identical to the laptop panel.
- The nested KWin chose NVIDIA EGL while Wine renders on Intel. NVIDIA did not
  wait for Intel's implicit fences and captures showed torn, half-written
  frames. The nested KWin now uses Mesa EGL (Intel), as the live session does.
- Under Wayland, `SetCursorPos` does not decide where an injected click lands.
  `typer.exe` moves the pointer with an absolute `SendInput` event first.

### One-pixel page movement

Not a compositor or surface-placement fault. GPU child geometry is identical
on every tab (`uistack` trace: document view at logical 3,181, 2042x1074).
Word itself lays out the Insert tab's ribbon 1 px shorter (ribbon 221 instead
of 222 physical px; document view 1344 instead of 1343). Accessibility rects
show why: every group on Home/Layout is 120 px tall because their 20x20
dialog-box launchers (y 204-224) set the label row height; Insert has no
launchers, so its label row is the text line height and groups are 119 px.
Wine's Segoe UI metrics match the font tables and Windows rules (DirectWrite
natural 19.95 px, GDI-compatible 20.00 px; GDI tmHeight 20 = 16 + 4 at
-15 px), so the difference is NetUI's own rounding of the label line. Whether
native Word also moves 1 px on Insert at 125% has not been checked; a Windows
measurement would settle it.

### GPU child resize race (not fixed)

When the ribbon collapses or expands (double-click a tab, Ctrl+F1), the
document view's GPU subsurface can show its new size at its old position for
a frame: the captured window grew 94 px and the page extended below the status
bar. The present path re-reads window geometry each present; a present during
a multi-window SetWindowPos batch can see the child's new size before its
parent's new position. A real fix needs subsurface position and buffer to be
applied together (synchronized commit or deferring presents during a batch).
Clicks closer together than the double-click time triggered this in tests;
the click benchmark now spaces clicks 650 ms apart.

### Matched results in the isolated session (Word, clicked tabs)

| Runner | Tab changes | Document flash frames | Page offset |
| --- | ---: | ---: | --- |
| Installed | 45 | 17 (6, 7, 4) | 0 / -1 px by tab |
| Candidate | 45 | 0 | 0 / -1 px by tab |

Fast keyboard switching, the original crash reproduction: candidate passed
10 rounds (300 changes) without a debugger, with no unhandled exception and no
flash frames.

## Verification

- Composition tests: **232 checks, zero failures**. The new visual-offset
  CommitNeeded regression fails before the notification fix and passes after it.
- Shell stream tests: **20,881 checks, zero failures**, one existing expected
  failure for memory-stream cloning.
- Earlier Word resize runs selected a hidden helper window. Their advertised
  12 resize/maximize cycles do **not** establish visible-window resize coverage.
  With the corrected visible-window helper and final graphics bundle, three
  desktop runs passed 24 visible resize/maximize cycles before the latest
  Wayland change. The latest build passes eight more cycles with window
  effects enabled, four in the clone and four in the regular prefix, with
  spelling cards between them. The harness rejects caught graphics access violations;
  checking only for an unhandled exception missed earlier renderer faults.
- A 500-frame concurrent Direct2D/D3D rendering regression produced 104
  corrupted frames with the old draw transaction and the locally built DXVK.
  It produces zero corrupted frames with the synchronization fix, on both
  64-bit and 32-bit builds.
- Excel's exact Recommended Charts → third recommendation (Scatter) sequence
  passed three desktop runs at 179% zoom. Each run verified chart type, saved
  and inspected the XLSX, and polled responsiveness after insertion.
- A destroyed-window D3D11 swapchain test crashes before the lifetime fix and
  survives all four destruction/present cycles afterward.
- A two-process DPI test reproduces unsigned coordinate overflow before the
  server fix and gets all four expected signed coordinates afterward.
- The targeted Direct2D custom-effect test passes the new callback-order
  assertion. One pre-existing unsupported custom-shader rendering failure
  remains (34 checks, one failure, one expected failure).
- Excel's object-model round trip passed 10 assertions: formulas, four chart
  type changes, 100 scatter points, XLSX save/reopen, and PDF export.
- PowerPoint created and reopened five slides with text and shapes, ran a
  slideshow, exported PDF and quit successfully after the COM cleanup fix.
  All three presentation assertions and shutdown now pass.
- Wine marshaling tests: **1240 checks, zero failures**, 35 existing expected
  failures, with both the control and corrected COM cleanup.
- A two-process COM regression disconnects an STA object during an RPC. Before
  the fix, three interface releases run on the wrong thread. After the fix,
  all releases run on the owning thread, and the child's call succeeds.
- The printer helper was tested with CUPS unavailable in a disposable prefix:
  installation succeeds, and repeating it preserves the configured default.
- An automated click changed `consectetur` to `nonsecretor`. The test saved a
  DOCX, verified its XML, reopened it in Word, and verified the correction.
- With all three apps open together, six app switches and scrolling checks
  pass. All apps remain responsive, the renderer-fault scans pass, and the
  clean Quit calls succeed. Outputs: `/tmp/tuxoffice-multi-app-normal/`.
- The combined graphics build passes 21 object-model assertions across Word,
  Excel and PowerPoint. The harness additionally inspects saved packages,
  extracts and verifies PDF text, and confirms all three processes exit after
  Quit. Outputs: `/tmp/tuxoffice-suite-wayland-final/`.
- Expanded tests pass **36 assertions**: 11 Word, 17 Excel and eight PowerPoint.
  They add tracked changes, sorting, copied formulas, conditional formatting,
  an editable slide table and an embedded scatter chart. Saved OLE Package
  data is checked independently. Outputs: `/tmp/tuxoffice-suite-expanded-final/`.
- A full Excel chart-editor UI test passes nine PowerPoint assertions and
  independently verifies that an actual cell edit to 74 survives saving the
  presentation. It waits for the full Excel window, uses Alt+F4 to close it,
  rejects unhandled exceptions and checks that both apps exit after Quit.
  Outputs: `/tmp/tuxoffice-embedded-chart-ui-final/`.
- Five final spelling-card timing runs show a visible popup in 77–199 ms and final
  pixels in 490–946 ms (median 588 ms), with window effects enabled. These are capture-based upper bounds;
  the saved final images were inspected and include all three action icons.
- A wide-area typing trial retained all 120 injected characters, with its
  first visible update at 11 ms. Pixel changes include caret and text reflow,
  so this does not establish a latency for each character. An earlier crop
  missed the first line and is excluded from performance conclusions.
- Tests use a cloned Office prefix. Recent chart and scrolling tests run on
  the actual desktop at 1.25 scale. The earlier isolated KWin output has a
  different geometry/scale and is insufficient for desktop performance claims.
- Repeated hard-killing of Word caused recovery/session-restore startup
  delays. The harness now attempts a normal COM Quit before stopping Wine
  and records readiness attempts and failure summaries.

Useful artifacts from this run are under `/tmp/tuxoffice-*`; these are
temporary, not repository fixtures. The restored card screenshot is
`bench/suggestion-card-2026-10-25.png`. The functional test output is
`/tmp/tuxoffice-spelling-regression-clean-quit/`.

## Running the automated tests

Start an isolated display, keeping that terminal/process running:

```sh
tests/isolated-session.sh "$HOME/.cache/tuxoffice-test"
```

In another terminal:

```sh
tests/isolated-run.py "$HOME/.cache/tuxoffice-test" \
  tests/spelling-functional.sh /tmp/tuxoffice-spelling-test
tests/isolated-run.py "$HOME/.cache/tuxoffice-test" \
  tests/hang-hunt.sh /tmp/tuxoffice-resize-test resize-popup 20
```

The helpers are built by `tests/build-helpers.sh`. The default test document
is `~/Documents/TuxOffice-test/render-test.docx` and must contain the
misspelling `consectetur`. Tests require KWin, qdbus6, gdb, winegcc, and the
Python dbus and Pillow modules. They intentionally edit only the isolated
test document and save results to fresh output filenames.

## Performance and remaining work

The final graphics build was measured on the actual desktop at 1.25 scale.
Three rounds per app used 120 wheel ticks at 50 ms spacing. These numbers
measure changes in a captured region, including capture overhead, rather than
whole-window FPS or a latency for every input.

| App and document | Median first visible change | Visible changes/second | Median longest interval |
| --- | ---: | ---: | ---: |
| Word, 1000 paragraphs | 62 ms | 18.51 | 134 ms |
| Excel, 50,000 rows | 77 ms | 20.00 | 97 ms |
| PowerPoint, 50 slide thumbnails | 102 ms | 18.50 | 100 ms |

PowerPoint's earlier built-in graphics result was 4.64 changes/second and a
600 ms median longest interval. The combined graphics build improves those
measurements by about 4.0 times and 6.0 times respectively. Final built-in
versus DXVK Excel measurements are similar in responsiveness, with built-in
D3D using slightly less CPU in this workload.

A same-process Word test with two documents open passed three rounds with
18.01 changes/second and a 109 ms median longest interval. The harness now
checks the Wine foreground title, synchronizes document stacking and verifies
the document under the pointer. Merely raising a KWin window could leave
synthetic wheel events targeting another Word document. Earlier zero-update
control runs did not verify routing and are inconclusive. A corrected three-round
comparison using built-in D3D in both runners shows 11.48 versus 18.14 changes
per second, and a median longest gap of 1044 versus 169 ms, for the older
versus updated Wine builds. Median first updates were 98 versus 52 ms. This
measures the combined Wine changes. The CommitNeeded unit regression also
passes independently.

Higher input rates still expose limits. At roughly 60 wheel ticks/second,
Word and Excel showed 27 and 32 region changes/second in one run each. Three
PowerPoint runs with 250 imported slides showed 15.76–18.42 changes/second
and longest intervals of 168–295 ms. The deck's imported slide count was
verified through COM. An earlier 50-slide high-rate run reached the scrolling
boundary and is excluded. Further performance work is needed under this load.

Excel also completed a 600,000-formula workload, five full recalculations,
and a 200,000-cell readback. Recalculation took 0.40 seconds total after the
GPU environment fix. Both the readback checksum and SUMPRODUCT result match
independent Python sums. This default COM-launched trial now selects Intel,
  matching desktop scrolling; the earlier NVIDIA trial took 0.38 seconds.

Measurement data is retained in `bench/scrolling-2026-10-25.json`,
`bench/excel-calc-2026-10-25.json` and `bench/functional-2026-10-25.json`.
Earlier initial-latency figures that mixed CLOCK_MONOTONIC and
CLOCK_MONOTONIC_RAW are invalid. The corrected measurements use RAW, matching
Wine GetTickCount64. No matched Windows baseline exists; Windows parity is
unverified.

Remaining limitations:

- Card border/shadow appearance still needs refinement. The action icons are
  visible, the separate shadow window is fixed, and applying and saving a
  suggestion passes. Native Windows visual parity has not been established.
- A second resize crash was traced to DXVK resource-allocation pool corruption.
  External image/buffer import now takes the same allocator lock as allocation
  and release. A public-API concurrent-import test crashes on both architectures
  before the patch and passes three trials per architecture afterward: 480,000
  imports plus 480,000 ordinary buffers, with zero failures. This distinguishes
  the new fix from the earlier context-state lock. Both are bundled and installed.
- A window-order cache reduced API loop overhead but did not materially improve
  scrolling in quiet, matched desktop trials. That experiment was removed.
- Rapid ribbon switching triggered an intermittent Office background-layout
  access violation in `PrefetchAxis::Add`. Root cause found (see below); the
  fix is in the candidate runner only, together with the GPU-child change.
- Speech is deferred at the user's request unless it blocks functionality.
- One updated built-in D3D round still had a 1237 ms scrolling gap. The
  latest default DXVK Excel trial had a 340 ms gap in its first round;
  intermittent stalls are not considered eliminated.
- An automation sequence that calls Workbook.Close on a workbook reference
  obtained before the chart transitions into full Excel can crash Excel at
  EXCEL.EXE+0x15a61e5. Waiting longer instead leaves that reference disconnected.
  Closing the actual full editor through its UI passes, as does the embedded
  grid workflow. The automation failure reproduces with shadows disabled and
  older COM/Wayland implementations; native Windows behavior is unverified.
- The Direct2D custom-effect test still has one pre-existing unsupported
  custom-shader rendering failure; the new draw-info ordering check passes.
- Broader feature coverage remains necessary. The 21 object-model checks and
  targeted interactive regressions cover selected workflows in Word, Excel
  and PowerPoint, rather than every Office feature or app.
- The no-printer setup fallback passes independent tests, but a completely
  fresh Office installation, activation and font provisioning have not been
  re-run from an empty prefix in this session.

This is a working compatibility setup under development, not a claim that
every Microsoft Office feature works on Linux.
