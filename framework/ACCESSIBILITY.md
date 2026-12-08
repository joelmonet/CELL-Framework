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

## Audit an editor

`cell/ui_accessibility_audit.hpp` checks an editor the way a screen-reader
or keyboard user would meet it. It runs offscreen, with no window or
display, so it fits unit tests and CI:

```cpp
MyEditor editor(engine);
const auto audit = cell::ui::auditAccessibility(editor);
std::cout << audit.text();          // or audit.json(); audit.passed() == no errors
```

For a built plug-in with a native editor, Doctor audits a fresh instance:
`cell doctor MyPlugin --plugin build/MyPlugin.clap --replay TRACE --accessibility`.
Errors fail the run.

| Rule | Severity | Finds |
| --- | --- | --- |
| `name` | error | an interactive control with no accessible name |
| `range` | error | a value without a valid range, or outside it |
| `bounds` | error | a control with no area or outside the editor |
| `identity` | error / warning | duplicate identities (actions reach the wrong control) / missing ones |
| `focus` | error | `focusedControl()` naming a control that isn't listed |
| `keyboard` | error / warning | Tab never focuses a control / some controls are never reached |
| `accessible-focus` | warning | a control refusing focus requested by a screen reader |
| `value-text` | warning | a slider or field whose value is read as a bare number |
| `target-size` | warning | a target smaller than 24 x 24 (WCAG 2.5.8) |
| `duplicate-name` | warning | several controls of one role sharing a name |

`auditThemeContrast(theme)` checks a theme's colours against WCAG contrast:
`ink` and `muted` text on `background`, `panel` and `surface` need 4.5:1, and
`accent` and `edge` need 3:1 against what they mark. `contrastRatio(a, b)`
gives the ratio for any pair.

Current results for the SDK's own UI:

- The theme editor passes with no errors. Its 21-pixel-tall rows are
  reported under `target-size`.
- The default theme passes for `ink` text. `muted` on `surface` is 3.44:1
  and `edge` on `background` is 2.88:1. Both are design decisions left open.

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

## Announcements

`Editor::announce(text, politeness)` asks the screen reader to say something
without moving focus. Use it for results the user would otherwise have to go
looking for: a preset loaded, an analysis finished, output clipping, a
licence problem. Widget editors call it on their host:
`getWidgetHost()->announce(...)`.

```cpp
announce("Preset Warm Tape loaded");
announce("Output clipping", Politeness::assertive);
```

- `polite` (the default) waits until current speech finishes. `assertive`
  interrupts it, so keep it for warnings.
- Messages are queued on the GUI thread and sent on the window's next frame.
  They are plain text: control characters become spaces, and text is cut to
  500 bytes on a character boundary.
- The same text repeated within half a second is spoken once. At most eight
  messages wait at once, and the oldest is dropped first.
- With no window, or no screen reader running, messages are discarded.

| Platform | Sent as |
| --- | --- |
| Windows | `UiaRaiseNotificationEvent` (Windows 10 1709 or later). Polite uses `NotificationProcessing_All`; assertive uses `ImportantMostRecent`. Only sent while a UI Automation client is listening. |
| macOS | `NSAccessibilityAnnouncementRequestedNotification` on the application, with medium or high priority. |
| Linux | AT-SPI `Object:Announcement` from the editor frame, with politeness 1 or 2. Orca 45 or later speaks it. |

`cell_ui_accessibility` tests the queue rules. `cell_atspi` checks the
Linux signal, its text and its politeness with a separate `dbus-monitor`
process. The Windows and macOS calls are compiled in CI, but no one has yet
listened to them with Narrator, NVDA or VoiceOver.

## System settings

A native `Window` reads the user's accessibility and appearance settings when
it opens, and again whenever they change. It passes them to
`Editor::systemAccessibilityChanged(const SystemAccessibility&)`. The default
handler stores them in `Editor::accessibilitySettings` and repaints. Widget
editors also receive the call on every `Component`, parents first.

| Setting | Windows | macOS | Linux (XDG desktop portal) |
| --- | --- | --- | --- |
| `highContrast` | High contrast theme | Increase contrast | `contrast`, GNOME `high-contrast` |
| `reduceMotion` | Animation effects off | Reduce motion | `reduced-motion`, GNOME `enable-animations` off |
| `reduceTransparency` | Transparency effects off | Reduce transparency | not reported |
| `darkMode` | App mode dark | Dark appearance | `color-scheme` dark |
| `textScale` | Text size (100–225 %) | not available for custom views | GNOME text scaling factor |

When the settings are re-read:

- Windows: on `WM_SETTINGCHANGE`, `WM_THEMECHANGED` and `WM_SYSCOLORCHANGE`.
- macOS: every two seconds, from the display timer. The read is cheap.
- Linux: whenever the window gains focus. The portal is queried over the
  session bus with a 250 ms limit. No service is started, and without a
  portal the defaults are used.

Set `CELL_SYSTEM_ACCESSIBILITY` to override the system. Examples:
`high-contrast,reduce-motion,reduce-transparency,dark,text-scale=1.5`.
An empty value means everything is off.

`themes::adaptToSystem(theme, settings)` returns a themed copy:

- With high contrast, text reaches 7:1 against every surface (WCAG 1.4.6).
  Secondary text, edges, value indicators and graph lines reach 4.5:1. Each
  color moves toward white or black only as far as needed, so the hue is
  kept where possible. Surfaces are left unchanged. Glow and texture are
  removed.
- With reduced transparency, glow and texture are removed.
- The text scale multiplies `fontScale`, within the valid range of
  0.75 to 1.5.

Reduced motion has no theme property. Editors should check
`accessibilitySettings.reduceMotion` and skip animation that is not
essential, such as meter ballistics, glow pulses and eased transitions.

```cpp
void systemAccessibilityChanged(const cell::ui::SystemAccessibility& s) override {
    theme = cell::ui::themes::adaptToSystem(baseTheme, s);
    Editor::systemAccessibilityChanged(s);  // stores and repaints
}
```

Tested by `cell_system_accessibility`. It covers the override, the theme
adaptation on dark and light themes (checked with `auditThemeContrast`),
change notification, and the widget broadcast. On Linux it also runs a fake
portal on a private bus, which covers both the `ReadOne` and the older
`Read` reply shapes. `cell_native_x11_window` checks that an opened window
delivers the settings. The Windows and macOS readers are compiled in CI but
not yet checked against a changed system setting.
