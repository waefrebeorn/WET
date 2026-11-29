# ".NET replacement" — what that means, measured

WET's one-line pitch is "WuBu's .NET". That sentence hides two different claims,
and they have very different costs. This page separates them so the parity work
has a target that can be scored.

## The two claims

**A. App framework parity (WPF).** A declarative UI stack: element tree,
measure/arrange layout, routed input, controls, styling. Counterpart:
`PresentationFramework` — `FrameworkElement`, `Panel`, `Control`
(<https://learn.microsoft.com/dotnet/api/system.windows.frameworkelement>).

**B. Runtime parity (CLR/BCL).** ECMA-335, *Common Language Infrastructure*,
Partitions I–VI (<https://ecma-international.org/publications-and-standards/standards/ecma-335/>):

| partition | content | WET today |
|---|---|---|
| I | CTS, Virtual Execution System, CLS | none |
| II | metadata: physical layout, table set, `ilasm` semantics | none |
| III | CIL instruction set | none |
| IV | profiles + libraries (`CLILibrary.xml`) | none — the BCL is Wua's stdlib |
| V | debug interchange format | none |
| VI | annexes, sample ILAsm programs | none |

So: **in sense A WET is a real, small implementation; in sense B it is at zero.**
Saying "complete .NET framework replacement" without that split is not a claim
anyone can check.

## WET measured against WPF

Conditions: `git describe` at the commit that added this file, `wc -l` over the
repo's `*.c`/`*.h`, `make test` on Windows/gcc 16.1.

- **Size**: 4,190 lines of C11 across 7 sources — 10 controls (`label`,
  `button`, `textbox`, `checkbox`, `listbox`, `progress`, `slider`,
  `separator`, `groupbox`, `image`), 4 panels (`stack`, `dock`, `canvas`,
  `grid`), 13 events, one `messagebox`.
- **Tests**: 76 framework checks + 45 Lua-binding checks, 0 failures.
- **Present and WPF-shaped**: two-pass measure/arrange, panel-owned layout,
  bubbling handlers, `wet.find(id)` proxy over the live widget, Lua table DSL in
  place of XAML.

WPF's counterpart surface, absent here:

| WPF area | what it gives you | WET |
|---|---|---|
| Dependency properties | inheritance, coercion, change notification, animation targets | plain fields |
| Styles / templates (`ControlTemplate`, `DataTemplate`) | re-skin without touching logic | none |
| Data binding (`Binding`, `INotifyPropertyChanged`, converters) | model→view without glue code | manual `onchange` handlers |
| Resources / `ResourceDictionary` | themeable assets, lookups up the tree | none |
| Animation / storyboards | declarative transitions | none |
| Text stack (`TextBlock`, `FlowDocument`, rich text, IME) | real typography | single-line string draw |
| Input: commands, `ICommand`, focus scopes, input bindings, drag/drop | the rest of the event model | click/focus/key/mouse raw events |
| Accessibility (`AutomationPeer`, UIA) | screen readers | none |
| Control set | ~60 first-party controls + `ItemsControl` virtualization | 10 controls, no virtualization |
| XAML compiler, markup extensions, `x:Name` scopes | tooling | Lua runtime construction only |

## What a gate would have to assert

The repo's own docs already name the missing one: a **headless applet host** that
loads a fixture `.wet` file, runs layout, renders, and asserts both the resulting
pixels and the hit-test rects. The current suites assert the tree shape and
geometry in C, which cannot catch a regression that renders the wrong thing in
the right place.

Order that follows from the table:

1. **Headless fixture host** (declared gap, cheap, makes every later change
   testable): fixture `.wet` → tree → layout rects → framebuffer bytes → assert.
2. **Property/notification layer** — the prerequisite for binding, styling and
   animation; without dependency-property semantics each of those is a re-write.
3. **Templates + resources** — the difference between a widget kit and a
   framework; also the only way to prove skins are data.
4. **Binding** (`onchange` is not binding; needs a path language and change
   notification).
5. **Text and input depth** (multiline, selection, IME, commands).
6. Accessibility and virtualization last — they constrain every control's
   internal model, so they are cheaper once the property layer is stable.

Sense B (CLR/BCL) is a separate project, not a WET milestone: metadata tables,
CIL, a VES and a BCL subset. Nothing in the current tree is a step toward it
except the C11 substrate itself, and pretending otherwise would make the
roadmap unfalsifiable.
