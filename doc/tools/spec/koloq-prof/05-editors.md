# 5. Editors

**Status: written; the VS Code extension (the repository `vscode-koloq`, `src/profile/`).**

An editor reads the profile file (chapter 3) as `koloq-prof` does; it computes the same views
(1.4) and shows them. What follows is what the Koloq extension for VS Code does.

## 5.1 Opening a profile

1. A `.kqprof` file opens in the **profile viewer** (a custom editor). Its head is the
   program, the VM, the platform, the mode, the wall time and the total.
2. Its tabs:
   - **Functions**: the functions, sortable by any column and filtered by name; a click shows
     a function's callers and callees, with the time of those calls; a function's name leads
     to its definition through the workspace's symbols;
   - **Flame graph**: the stacks, zoomed on a click;
   - **Timeline**, when the profile has one (3.6);
   - **Heap**, when it has a heap (3.8): the five largest heaps' curves, every heap's
     largest and last live bytes, the live objects at the peak by type and where they were
     born;
   - **Compare**, when it was opened against another profile (5.3).
3. A sampled profile shows samples where an instrumented one shows calls, and no
   instructions or allocation counts.
4. A file that is not a profile, or of another version, opens with its error shown.

*(tested by `V/a .kqprof opens in the profile viewer, a broken one too (its error shown)`,
`V/callers and callees, with the time of the calls`, `V/the flame tree keeps the stacks, cut
under its share`, `V/the heap: collections by kind, the largest heap first, the peak's types
of one name together`, `V/a sampled profile: its samples in place of calls, its period read`)*

## 5.2 The costs in the margin

1. Opening a sampled profile with lines (3.7) puts each line's costs at the end of that line
   in every editor of its file: its self time (with its natives' when they add to it) and
   its inclusive time; a hover gives its samples, its share and its allocated bytes. A line
   whose own time with its natives is at least 1 % of the total is highlighted and marked in
   the overview ruler.
2. An editor's file is the profile's file under its package's root when the profile keeps
   the roots (`source_roots`), else the profile's file whose path the editor's path ends
   with (at a separator, the longest).
3. **Koloq: Hide Profile Costs** removes them.

*(tested by `V/the costs in the margin: a profile opened decorates its lines, Hide Profile
Costs clears them`, `V/a sampled profile's lines: by file and line, a file matched by the end
of its path`)*

## 5.3 Comparing two profiles

1. **Koloq: Compare Profiles** asks for the profile before and the profile after (or takes
   them as arguments), then opens the one after in the viewer, beside the active editor,
   compared with the one before.
2. Its **Compare** tab lists each function, matched by name, with its inclusive and self
   times before and after and their change, the largest change of inclusive time first; it
   warns when one profile is sampled and the other instrumented (2.3 rule 2).
3. When the one after is sampled, each line's cost in the margin carries its change since
   the one before (its self time with its natives; `Δ +2.0 ms`).

*(tested by `V/two profiles compared: by function, the largest change first; Compare
Profiles puts each line's change in the margin`)*

## 5.4 Profiling from the editor

1. **Koloq: Profile Program** runs `koloq profile` (the `koloq` specification, 6.32) on the
   package's program — its member, its run arguments (*Run Project with Arguments*'s) —, the
   profile in `<target>/<profile>/<package>.kqprof` (`--out`), and opens it; on a `.kqx` chosen
   in the explorer, it runs `koloq-prof run` on that file. It is in the editor's *Run* menu, beside
   *Run* and *Debug*, on a package with a program in the *Koloq Project* view, and on a `.kqx`
   in the explorer.
2. The build profiled is `release` (`koloq.profile.release`, default on: what is shipped,
   6.32 rule 6); off, the build profile chosen in the status bar.
3. Its settings give the profiler its options (`koloq-prof run`'s, 2.1):

   | Setting | Default | `koloq-prof run` |
   |---|---|---|
   | `koloq.profile.mode` | `sampled` | `instrumented`: `--instrument` |
   | `koloq.profile.samplePeriodMicroseconds` | 500 | `--period` |
   | `koloq.profile.allocBytes` | 0 (koloq-prof's, 262144) | `--alloc-bytes` (sampled) |
   | `koloq.profile.heap` | false | `--heap` |
   | `koloq.profile.timelineMicroseconds` | 0 (none) | `--timeline` |
   | `koloq.profile.nativeCpu` | false | `--native-cpu` |

4. Without `koloq-prof` or `kqvm-prof` beside the toolchain's tools, the profiling commands are not
   in the menus, and *Profile Program* says what is missing.

*(tested by `V/Profile Program on a .kqx: koloq-prof runs it, the profile is written and read
back`, `V/Profile Program on the package: koloq profile builds the release, the profile in the
target directory`, `V/nxpkg profile: release by default, the settings passed on, the program's
arguments after --`, `V/the settings choose koloq-prof's mode: sampled by default, instrumented, a
timeline instruments`)*

## 5.5 Profiling a test

1. The Test Explorer has a **Profile** run profile beside *Run*: the tests chosen run through
   `koloq test --prof` (the `koloq` specification, 6.13 rule 14) with the settings of 5.4 and
   its build profile; each test's profile is said in the run's output, then opened — the one
   chosen among them when there are several.

*(tested by `V/one test under the profiler: its profile, in the release build by default`)*

## 5.6 The profiles of the project

1. The *Koloq Project* view lists the profiles of the project under **Profiles**: the
   programs' (`<target>/<profile>/*.kqprof`) and the tests' (`test-profiles/`), the last
   written first, each with its build profile; a click opens it in the viewer; *Export*,
   *Compare Profiles* and *Delete* are on each. The list follows the files.
2. **Koloq: Export Profile…** (the explorer, the viewer's title, a profile of the view) writes a
   profile in a format of `koloq-prof export` (2.4): speedscope, folded stacks, pprof, pprof by
   source line, a Chrome trace. A format the profile cannot take (2.4 rule 2: by source line
   for an instrumented one, Chrome without a timeline or a heap) is said when chosen, without
   running `koloq-prof`.

*(tested by `V/the project's profiles: the programs' and the tests', the last written first`,
`V/Export Profile: the formats koloq-prof refuses said before running, the file written`)*
