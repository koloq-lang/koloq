# Demo: `ai` agents — `AgentLoop` and `Agent`

## Overview
A release-notes assistant on a scripted model (`ai.testing.MockModel`, no network, no key):
1. **`AgentLoop`**: a turn with two tools, run at once (`run`); the loop's hook
   `on_tool_call` refuses `publish`, so the model is told the call was refused.
2. **`Agent`**: the same loop run by an actor (`spawn<ai.Agent>(mov loop)`); `start` replies
   at once, the turn runs one step per message, and the observer (`ai.AgentObserver`) is
   asked to approve `publish` (`onPermission`) and does (`approve`).
3. **Cancel**: a second turn waits for an approval nobody gives (`status().waiting`), and is
   cancelled between two steps (`cancel`).

## Structure
- `src/main.kq`: the tools, the loop with its hook, the observer, the three scenes.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p ai_agent_demo`.

## Sample Output
```text
==================================================
   Koloq Demo: ai agents (AgentLoop, Agent)
==================================================

1. AgentLoop: a turn run at once; publish is refused without a person
   done: I drafted the notes, but publishing needs approval.
   tokens: 30 read, 10 written

2. Agent: the turn runs step by step; the observer approves publish
   turn 1: calls changes {"since":"0.3.0"}
   turn 1: changes -> since 0.3.0: faster start; a crash on empty files fixed
   turn 1: calls publish {"text":"0.4.0: faster start, a crash fixed"}
   turn 1: asks to run publish {"text":"0.4.0: faster start, a crash fixed"}
   approved by the release manager
   turn 1: publish -> published: 0.4.0: faster start, a crash fixed
   turn 1: says "Published the notes for 0.4.0."
   turn 1 ended: done after 3 steps
   (start had replied at once, with turn 1)

3. A turn cancelled while publish waits for a person
   waiting for 1 approval; cancelling
   turn 2 ended: cancelled after 1 steps
   running: no, turns so far: 2
```
