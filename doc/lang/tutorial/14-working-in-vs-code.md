# 14. Working in VS Code

The steps so far typed commands in a terminal. The Koloq extension for Visual Studio Code
runs the same commands and shows what they say where you write the code. You walk a small
project of its own, `tally`, through the whole day of a program: you create it, build and
run it, test it, debug it and profile it, without leaving the editor.

You need VS Code with the extension `koloq.koloq-vscode` (step 0 installed it). Start VS
Code from a shell where the toolchain is set up, or set `koloq.cliPath` to the toolchain's
`bin/` directory: [Installation](../guide/appendix-o-vscode.md#o1-installation) says how.
**Koloq: Check Toolchain**, in the Command Palette (`Ctrl+Shift+P`, `Cmd+Shift+P` on
macOS), says what the extension found.

## Create the project

Open the folder that will hold the project (*File > Open Folder…*), then a terminal in VS
Code (*Terminal > New Terminal*), and create the package there:

```sh
koloq new tally
```

```text
Created application 'tally' (kq) at <the folder>/tally
```

Open `tally` itself as the folder (*File > Open Folder…*): the extension works on the
folder that holds `koloq.toml`. The status bar now shows the package, the build profile,
`debug`, and the buttons **Build**, **Run** and **Test**; in the Explorer, the **Koloq
Project** view shows the package, its version and its targets.

![The Koloq Project view, here of a workspace of several packages](../guide/images/vscode/project-view.png)

`koloq new` wrote a library, `src/lib.kq`, a program that uses it, `src/main.kq`, and a
test, `tests/tally.kq`. `tally` counts the words of a text. Replace the library with:

```koloq from=tally/src/lib.kq
/# The library of `tally`: it counts the words of a text. #/
module tally

/#
Adds the words of `text` to `counts`: one more for each time a word appears. Words are
separated by spaces.
@param counts  Each word, with the number of times it was seen.
@param text    The text to count.
#/
export fn add(var counts : map<string, int64>, text : string) {
    for var word in text.split(" ") {
        if word == "" { continue }
        if counts.contains(word) {
            counts[word] += 1
        } else {
            counts[word] = 1
        }
    }
}
```

As you type, the editor completes `counts.` with the map's methods, and underlines a
misspelt name at once, with the compiler's message; hover `split` to read its
documentation.

![A Koloq source: highlighting, and the documentation of a standard-library call on hover](../guide/images/vscode/editor-hover.png)

## Build and run it

The program counts a long text, the same sentence twenty thousand times. Replace
`src/main.kq` with:

```koloq from=tally/src/main.kq
/# The program of `tally`: it counts the words of a long text. #/
program main

import io
import tally

fn main() {
    var counts : map<string, int64> = {}
    for var i in 0..20000 {
        tally.add(counts, "the cat saw the dog and the dog saw the cat")
    }
    for var word in ["the", "cat", "dog", "saw", "and"] {
        io.println("{word}: {counts[word]}")
    }
}
```

Click **Build** in the status bar (**Koloq: Build Project / Workspace**). It runs `koloq
build`; what it prints is in the *Output* panel, channel *Koloq Build*, and an error goes to
the **Problems** view, on its file and line: click it to go there. Then click **Run**, or
the ▶ button of the editor's title. The program prints:

```text from=tally/run.out
the: 80000
cat: 40000
dog: 40000
saw: 40000
and: 20000
```

<!-- Screenshot to come: ../guide/images/vscode/build-and-run.png — the status bar of tally (package, profile, Build, Run, Test) and the program's output after Run. -->

## Write a test and run it

Replace the test `koloq new` wrote, which was for its greeting, with tests of `add`:

```koloq from=tally/tests/tally.kq
/# The tests of `tally`, run by `koloq test`. #/
program tally_test

import test
import tally

fn test_add() {
    var counts : map<string, int64> = {}
    tally.add(counts, "the cat saw the dog")
    test.assert_eq<int64>(counts["the"], 2)
    test.assert_eq<int64>(counts["cat"], 1)
}

fn test_spaces() {
    var counts : map<string, int64> = {}
    tally.add(counts, "  a  b ")
    test.assert_eq<int64>(counts.len(), 2)
}

fn main() -> int32 {
    var runner : test.TestRunner = test.TestRunner()
    runner.add("add", test_add)
    runner.add("spaces", test_spaces)
    return runner.run_and_report()
}
```

Open the **Testing** view (the flask in the activity bar): it lists `tally`'s tests as
`koloq test` finds them, here the test program `tally`. Run them with ▶: each turns green.
Now break one on purpose: expect `3` for `"the"`, and run again. The test turns red, and
says why: `[FAIL] add : assert_eq failed: got 2, expected 3 (int64)`. Put `2` back.

![The tests of a package, run from the Testing view](../guide/images/vscode/testing.png)

The **Test** button of the status bar does the same without the view.

## Stop on a line

In `src/lib.kq`, click left of the line number of `counts[word] += 1`: a red dot, a
**breakpoint**. Press **F5**: with no `launch.json`, the extension builds the package of
the active file and starts it under the debugger. The program stops there the first time a
word comes back, at the second `the`:

- **Variables** shows `word`, `"the"`, `text`, and `counts`, the map (shown as a
  single value, `map#1`: it does not unfold);
- **Call Stack** shows `tally_add`, called from `main`;
- **Step Over** (F10) runs one line, **Step Into** (F11) goes into a call, **Continue**
  (F5) runs to the next stop.

![The debugger stopped at a breakpoint: the call stack and the local variables](../guide/images/vscode/debugger.png)

The breakpoint stops at every repeated word. To stop only where it matters, right-click
the red dot, *Edit Breakpoint…*, and give it a condition: `word == "and"`. Continue: the
next stop is on `and`. Remove the breakpoint (click the dot) and press F5 to finish the run.

## Where does the time go

Run **Koloq: Profile Program**, from the Command Palette or the menu of the editor's ▶
button. It builds the release of the program, runs it under the profiler, and opens the
profile, a `.kqprof` file, in the **profile viewer**: the functions, sorted by the time
they took with everything they called, or by their own; a flame graph; the heap.

On `tally`, most of the time is not in `add` itself but in what it calls: `split`, which
cuts the sentence into a new array of words each time, and its search for the spaces. The
editors show it too: each line that ran has its time at its end, the hottest highlighted.
**Koloq: Hide Profile Costs** takes them away. Step 11 showed how to change one thing and
compare two profiles; *Koloq: Compare Profiles* does it here.

<!-- Screenshot to come: ../guide/images/vscode/profile-viewer.png — the profile viewer on a sampled profile, its flame graph, and the costs in an editor's margin. -->

## What you learned

- The extension runs the toolchain's commands: **Build**, **Run** and **Test** in the status
  bar are `koloq build`, `koloq run` and `koloq test`.
- Errors go to the **Problems** view, tests to the **Testing** view, a failure with its
  reason.
- A breakpoint and **F5** stop the program on a line, with its variables and its calls; a
  condition stops it only where it matters.
- **Koloq: Profile Program** profiles the program and shows the costs in the margin of the
  source.

**Read next**: [Koloq in VS Code](../guide/appendix-o-vscode.md), the extension's chapter of
the guide: every command, view and setting.
Next step: [15. Where to go next](15-where-to-go-next.md).
