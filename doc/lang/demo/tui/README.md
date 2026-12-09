# Koloq TUI Demo Showcase & Reference Guide

This directory contains 7 production-grade interactive terminal demonstrations showcasing the full spectrum of capabilities provided by the Koloq standard library `std/tui` and `std/term`.

---

## Environment Setup & Quick Start

Each TUI demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, run one from `doc/lang/demo/`:

```bash
koloq run -p tui_hello_buffer_demo
```

or from its own directory with `koloq run`. The package names are listed with each
demo below.

---

## Demos Overview

| # | Directory | Name | Key Concept & Widgets |
|---|-----------|------|-----------------------|
| **01** | `01_hello_buffer` | Hello Buffer & Drop Shadows | Direct in-memory buffer drawing, TrueColor palette, 3D drop shadows |
| **02** | `02_layout_dashboard` | Layout & Dashboard | Flexbox-style constraint layouts (`fixed`, `fill`), metric cards, log streams |
| **03** | `03_form_controls` | Form Controls & Focus | `FocusManager`, `TextInput`, `Checkbox`, `RadioGroup`, `Button`, Tab cycle |
| **04** | `04_data_browser` | Master-Detail Data Browser | Two-pane view, selectable `List`, structured `Table` with column widths |
| **05** | `05_turbo_desktop` | Text-Mode MDI Desktop | Fullscreen MDI desktop, `Window` Z-ordering, `MenuBar`, `StatusLine`, tile/cascade |
| **06** | `06_system_monitor` | Real-Time System Monitor | Reactive 4 FPS loop, animated I/O spinner, CPU `Sparkline`, RAM `ProgressBar` |
| **07** | `07_mouse_interactive` | Mouse Canvas & Controls | SGR 1006 mouse tracking, clickable buttons, drag painting, coordinate inspector |

---

## Detailed Walkthrough per Demo

### 1. `01_hello_buffer`: Direct Buffer Drawing & Drop Shadows

* **Purpose:** Demonstrates low-level terminal buffer operations without widget abstractions.
* **Architecture:**
  - Allocates a `tui.Buffer(60, 14)` in memory.
  - Draws a centered card with Unicode rounded corners (`term.BorderStyle.ROUNDED`).
  - Implements a drop shadow: the card's rectangle offset by 2 columns and 1 row, filled with a `tui.Color.indexed(0)` background.
  - Emits the entire buffer atomically using `buf.dump_ansi()` to eliminate rendering flicker.
* **Execution:**
  ```bash
  koloq run -p tui_hello_buffer_demo   # from doc/lang/demo/
  ```

---

### 2. `02_layout_dashboard`: Constraint-Based Layouts

* **Purpose:** Demonstrates automatic screen partitioning using declarative constraints without manual coordinate calculations.
* **Architecture:**
  - **Vertical layout** divides the screen into Header (3 rows fixed), Content (flexible fill), and Footer (3 rows fixed).
  - **Horizontal layout** subdivides the Content into Navigation (25%), Telemetry (fill) and Activity Stream (fill).
  - A single frame, drawn once: the footer's keys show what an interactive version would take.
* **Execution:**
  ```bash
  koloq run -p tui_layout_dashboard_demo   # from doc/lang/demo/
  ```

---

### 3. `03_form_controls`: Form Controls & Focus Management

* **Purpose:** Renders a form's controls once, in a static snapshot: the focus is placed on the Save button by the program (no key is read).
* **Architecture:**
  - Uses `tui.FocusManager` to maintain a cyclic focus chain of interactive widgets.
  - Controls featured: `TextInput` (single-line text field), `Checkbox` (toggle boolean), `RadioGroup` (mutually exclusive choices), and `Button` (action callback).
  - Visual focus indicator: focused widgets are rendered with bold cyan highlights.
* **Execution:**
  ```bash
  koloq run -p tui_form_controls_demo   # from doc/lang/demo/
  ```

---

### 4. `04_data_browser`: Master-Detail View & Data Tables

* **Purpose:** Presents hierarchical or categorized data in a structured two-pane master-detail view.
* **Architecture:**
  - Left pane: `tui.ListWidget` displaying selectable service categories (`All services`, `Databases`, `API gateways`, `Job engines`, `Security & Auth`).
  - Right pane: `tui.Table` rendering multi-column records with percentage column widths (40/20/20/20).
* **Execution:**
  ```bash
  koloq run -p tui_data_browser_demo   # from doc/lang/demo/
  ```

---

### 5. `05_turbo_desktop`: CUA-Style MDI Desktop

* **Purpose:** A complete retro text-mode desktop environment with overlapping draggable windows.
* **Architecture:**
  - Enters alternate screen buffer (`\x1b[?1049h`) and raw input mode (`term.enable_raw_mode()`).
  - `tui.Desktop` renders a textured backdrop (`TURBO_DOTS`) and maintains a Z-ordered stack of `tui.Window` instances with drop shadows.
  - Differential row-addressed terminal output (`term.cursor_to(y, 1)`) prevents terminal auto-wrap double-spacing.
* **Interactive Controls:**
  - `Tab` / `F6` / `N`: Switch focus to next window.
  - `P`: Switch focus to previous window.
  - `1`, `2`, `3`: Bring specific window to front.
  - `C` / `F4`: Cascade windows.
  - `M` / `F5`: Tile windows.
  - `Q` / `Esc`: Exit cleanly.
* **Execution:**
  ```bash
  koloq run -p tui_turbo_desktop_demo   # from doc/lang/demo/
  ```

---

### 6. `06_system_monitor`: Real-Time System Monitor (`htop` Style)

* **Purpose:** High-frequency animated telemetry dashboard with rolling sparkline history and memory gauges.
* **Architecture:**
  - Reactive timer loop using non-blocking input: `term.read_key(250)` (4 FPS).
  - `tui.Sparkline` dynamically visualizes a rolling 36-sample CPU load history using 8 levels of Unicode block characters (` ▂▃▄▅▆▇█`).
  - `tui.ProgressBar` renders proportional memory usage (e.g. `6128 / 16384 MB`).
  - Animated I/O spinner (`| / - \`) turns on each tick in the header.
* **Interactive Controls:**
  - `Space`: Pause / resume telemetry updates.
  - `Q` / `Esc`: Exit and restore terminal.
* **Execution:**
  ```bash
  koloq run -p tui_system_monitor_demo   # from doc/lang/demo/
  ```

---

### 7. `07_mouse_interactive`: SGR Mouse Tracking & Interactive Canvas

* **Purpose:** Full pointer/mouse support using ANSI SGR 1006 extended tracking integrated with standard library `std/term` and `std/tui`.
* **Architecture:**
  - Activates extended mouse tracking on startup via `term.enable_mouse()` (`\x1b[?1000h\x1b[?1002h\x1b[?1006h`) and disables via `term.disable_mouse()`.
  - Captures input through `term.read_key()` with `term.Key.MOUSE` detection, decoded directly into `tui.Event` via `tui.Event.parse_sgr_mouse()` with 0-based coordinate alignment.
  - Full event categories supported: `MouseAction` (`PRESS`, `RELEASE`, `DRAG`, `SCROLL_UP`, `SCROLL_DOWN`) and `MouseButton` (`LEFT`, `RIGHT`, `MIDDLE`).
  - Native runtime token buffer in `term_natives` coalesces rapid drag movements to ensure smooth responsiveness and low CPU overhead.
* **Features & Controls:**
  - **Clickable Buttons:** Click `[ Brush ]`, `[ Color ]`, `[ Clear Canvas ]`, or `[ Quit ]`.
  - **Drawing Canvas:** Click and drag left mouse button to paint freely with the active brush and color.
  - **Right Click:** Erase cell under the cursor.
  - **Scroll Wheel:** Scroll up or down to cycle brush colors instantly.
  - **Telemetry Inspector:** Live display of mouse `(X, Y)` coordinates, action, button, and recent event log.
  - `Q` / `Esc`: Exit immediately.
* **Execution:**
  ```bash
  koloq run -p tui_mouse_interactive_demo   # from doc/lang/demo/
  ```
