# Screen readers and assistive technology

Native Cell editors are exposed to each platform's accessibility API:

| Platform | API | Typical clients |
| --- | --- | --- |
| Windows | UI Automation | Narrator, NVDA, JAWS |
| macOS | NSAccessibility | VoiceOver, Switch Control |
| Linux | AT-SPI 2 over D-Bus | Orca |

## What an editor provides

Nothing new. The providers read the metadata Cell editors already supply:

- `Editor::controls()`: one `ControlInfo` per interactive face, with role,
  name (`accessibleName`, else `label`), value text, unit, numeric value
  and range, enabled state, logical bounds and a stable `identity`.
- `Editor::focusedControl()`: the identity with keyboard focus.
- `Editor::accessibleAction(identity, action, value)`: focus, activate,
  increment, decrement and setValue.
- `Editor::title()`: the name of the editor itself.

`parameterInfo()` in `ui_components.hpp` already fills `ControlInfo` for
parameter knobs and their value fields.

**Checkable controls:** a `button` or `choice` with `hasValue` set is
checkable, and `value != 0` means checked or selected.

**Identities:** give each control a stable, non-zero `identity`.
Screen readers keep their place by it. Missing or duplicate identities
are replaced with ones derived from the parameter, role and position.
Those stay stable while the layout does, but not across layout changes.

## Role mapping

| `ControlInfo::Role` | UI Automation | NSAccessibility | AT-SPI |
| --- | --- | --- | --- |
| `slider` | Slider (RangeValue, Value) | Slider | slider (Value) |
| `textbox` | Edit (Value) | TextField | entry (editable, single line) |
| `button` | Button (Invoke) | Button | push button (Action) |
| checkable `button` | Button (Toggle) | CheckBox | toggle button (Action, checked) |
| `choice` | RadioButton (SelectionItem) | RadioButton | radio button (Action, checked) |
| `group` | Group | Group | grouping |

Value text is what screen readers announce ("−6 dB"). Typed values
("-12.5 dB", "440", with a typographic minus or a `+`) are parsed in a
locale-independent way. A unit other than the control's own, or an
out-of-range number, is refused, never clipped. Disabled controls refuse
everything except focus.

## Behaviour and costs

- **Dormant until needed.** UI Automation and NSAccessibility do no work
  until an assistive client first queries the editor. On Linux the provider
  connects only when the session's `org.a11y.Status` reports accessibility
  on (or `AT_SPI_BUS_ADDRESS` names a bus); it never starts the
  accessibility bus itself. `CELL_ACCESSIBILITY=0` turns the Linux provider off.
- **Snapshots.** Once a client has connected, each frame refreshes an immutable
  snapshot of the controls. Changes become events: focus, value or
  checked state, name, enabled state, bounds and structure.
- **Threads.** UI Automation calls in on its own threads. Those calls read
  snapshots only, and actions are queued (bounded to 64) and run on the GUI
  thread, so a screen reader can never block or deadlock the host.
  NSAccessibility and AT-SPI already run on the GUI thread.
- **Linux tree.** Each open editor is its own small accessible
  application (application → frame → controls), because an X11 plug-in
  window cannot join the host's accessibility tree.
- **No new link dependencies.** UIAutomationCore.dll and libdbus-1.so.3
  are loaded at runtime.

## Validation status

- Platform-neutral model (`cell_ui_accessibility`): identities, hit
  testing, value parsing, change events, refusals and cross-thread queueing.
- Linux (`cell_atspi`): tested end to end on a private D-Bus bus with
  `gdbus` and `dbus-monitor` as separate client processes. Covers tree,
  roles, names, values, setting values, refusals, actions, the state set,
  screen extents, hit testing and every event type, plus a `Window`
  integration check.
- Windows (`cell_windows_accessibility`, `windows-ui` CI job): a real UI
  Automation client reads the tree, names, control types and value text,
  sets values by number and by typed text, toggles, and checks screen bounds.
- macOS (`cell_macos_native_ui`, `macos-ui` CI job): drives the whole
  NSAccessibility interface in-process, the way VoiceOver calls it.
- Not yet: listening tests with Narrator, NVDA, JAWS, VoiceOver and Orca
  inside real DAW hosts, and focus hand-off between a host and an embedded
  editor.

## Widget editors

Editors built with `cell/widgets` need no accessibility code: `WidgetHost`
builds the controls from the visible component tree in reading order.

| Widget | Exposed as |
| --- | --- |
| `Slider` | slider with its range and value text (`getTextFromValue`) |
| `TextButton`, `Button` | button |
| `ToggleButton`, or a button with `setClickingTogglesState(true)` | checkable button |
| any button with a radio group | choice (selected state) |
| `ComboBox` | button whose value is the current choice; activate opens it, increment/decrement step through it |
| `TextEditor` | text field (disabled when read-only) |

Names come from the component's `title` property (`setTitle`), then its
name, a button's text, then its tooltip. Plain containers are walked into,
and a control's own parts (a slider's text box) are not exposed separately.
Static `Label`s are not controls. Screen-reader edits to a slider are one
complete gesture (`onDragStart`/`onDragEnd`), so a host records a single
automation change. Tested by `cell_widget_accessibility`.
