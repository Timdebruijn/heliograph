# Accessibility statement for Heliograph

This statement covers the three web interfaces of Heliograph: the dashboard that a bridge serves, the setup portal it serves while it has no WiFi, and the web installer on GitHub Pages. It follows the structure of the [W3C accessibility statement](https://www.w3.org/WAI/planning/statements/) and describes Heliograph v0.42.0.

## Conformance status

Heliograph is **partially conformant** with the [Web Content Accessibility Guidelines (WCAG) 2.2](https://www.w3.org/TR/WCAG22/), level AA. Partially conformant means that some parts of the content do not fully conform to the accessibility standard. Those parts are listed under [Known limitations](#known-limitations).

## How this was assessed

This is a self-evaluation. Nobody outside the project has audited Heliograph.

On 6 November 2026 the three interfaces, then v0.32.0, were audited against all 55 level A and AA criteria of WCAG 2.2: by reading the source, with automated checks (axe-core) in Chrome, with scripted keyboard walks through every tab, and with measurements of contrast and layout at 320 px, in the light and the dark theme, in forced colours and with a deuteranopia simulation. Two of its findings were fixed in v0.33.1: a "Saved." confirmation that the next repaint wiped before anyone could read it, and result messages that were shown but never announced.

On 8 December 2026 the interfaces, then v0.40.0 (commit `12bc0ec`), were audited again in the same way, now also at 768 and 1024 px and with the open states of the dashboard (the add-inverter wizard, the device editor, the MQTT and network settings) measured as well as the five tabs. It counted 15 of the 55 criteria as not met, 28 as met, 11 as not applicable and one, the wording of error messages that come from the firmware, as not tested. Most of the 15 fail in one or two places. Fixes for part of them followed in v0.40.1 and v0.41.0: they were checked with scripted scenarios in `tools/check_dashboard_layout.py` and by hand in Chrome, not with a new audit. The list under Known limitations is what is left.

v0.42.0 added screens that change an inverter's bus address, in the add-inverter wizard and on an inverter's card. They follow the same rules: each field has a label, an error is tied to its field, and a new step moves the focus to its heading. A scripted scenario in Chrome checks the steps, that focus and the fit at 390 and 1000 px. They were not part of either audit.

The dashboard was measured against the demo fleet in `tools/demo_fleet.js`, served by `tools/preview_web.py`: one single-phase inverter, one three-phase hybrid with a battery and one inverter that never answered. The setup portal was measured in its first-run mode, with no password set.

Not part of these assessments:

- a test with a real screen reader (NVDA, JAWS, VoiceOver) or with voice control;
- a test with people who rely on assistive technology;
- Safari and Firefox, and a real phone (the phone width was emulated in Chrome);
- states the demo fleet cannot show: the admin sign-in opening on its own after a refused request, a firmware update that fails, a bridge that stops answering, and a real inverter fault;
- the setup portal's reconfigure mode, for a bridge that already has a password and lost its WiFi;
- the inside of the install button on the web installer, which comes from [ESP Web Tools](https://esphome.github.io/esp-web-tools/).

## What the interface provides

- Every field has a name: a visible label tied to it, or, for the three small selects (log level, register space, the list of networks that Scan finds), an `aria-label`. Password fields carry the right `autocomplete` tokens, and pasting into them works.
- The settings panels are forms: Enter in a field saves, as the Save button does. The hint under a field is read with it, and the setup portal marks its required fields as required.
- A save in a dashboard settings panel or the add-inverter wizard, or in the setup portal, that the page can already tell is wrong, such as a port outside 1 to 65535 or an admin password typed differently twice, is stopped before it is sent: the field is marked invalid, the message is tied to it and the focus moves there, or the message is announced when the focus is already on it. A Save or Confirm that waits for a choice stays reachable with the keyboard and says what is missing.
- A new admin password is typed twice, in the setup portal and on the dashboard, because a typing error there can only be undone by a reset on the board. The setup portal has a Show passwords box that shows what was typed in its password fields.
- The admin sign-in is a native modal dialog with a name: the focus goes to the password field, Tab stays inside the dialog, Escape closes it and the focus returns to the button that opened it. A refused password is announced. Its title is "Sign in as admin" and its button "Sign in", the words the log's "Sign in to read it" uses too. When a button has just asked for it, it names that button, and a cancelled sign-in is said where the action reports its result.
- What an action did is announced: saving, refusing, restoring and copying, and the two settings that save the moment they change (the log level and the check for updates), go through two live regions that exist from the moment the page loads, and the same message twice is read twice. Progress of a firmware upload is a progress bar with a name and a value.
- The focus stays where it was when the dashboard redraws: a panel's button keeps it when the panel opens and gets it back when the panel closes, and says whether its panel is open; a link or button on Live keeps it through a refresh, and a refresh never takes the focus back from somewhere you moved it.
- Controls that act, such as Reload, Try again and the update badge, are buttons, also where they are drawn as a link in running text or as a tag, so a screen reader announces them as buttons and Space presses them.
- The dashboard has one level-1 heading, a heading for the open tab and a heading for every card that has a title, so a screen reader can jump by heading. Its navigation is named, the open tab is marked as the current page and named in the page title, and a skip link, visible only when it has the keyboard focus, jumps to the main content. The status chips and the error banner sit in a labelled region.
- The setup portal and the web installer have a main landmark and headings on their cards.
- Buttons that repeat on every inverter, and the Change buttons on Bridge, carry the name of what they act on in their accessible name, which begins with the text on the button. Key and value tables mark the key as a row header and the other tables mark their column headers. The trend of a sparkline is given in words; the level bars, which repeat a percentage shown as text, and the arrows are hidden from assistive technology, and a missing reading on Live and in the readings lists is read as "no value".
- The steps of the add-inverter wizard are a list, with the current step marked.
- Typing is never interrupted: the dashboard refreshes its readings up to once a second, but leaves a field that is being typed in, an open select and selected text alone.
- Text is at least 4.5 to 1 against its background in both themes. The interface follows the system's light or dark theme.
- The edge of every text field and select, on the dashboard, the setup portal and the web installer, is at least 3 to 1 against the card and against the field itself, in both themes. A disabled field keeps a faint edge.
- Every view that was measured fits a window 320 px wide, which is what a desktop shows at 400 % zoom, without scrolling sideways, and nothing is cut off with the wider text spacing of WCAG 1.4.12. At that size the tab row wraps so all five tabs show, and the sign-in window keeps its buttons in view in a window 256 px high.
- Text follows the default font size set in the browser, as well as the page zoom.
- In forced colours the status dots and the level bars keep their colours, a dot has an edge, the upload bar is drawn in the highlight colour and the open tab has an outline.
- A state is not told by colour alone. The open tab is bold and underlined, and the current step of the add-inverter wizard is bold. The status chips say their state in words ("Inverter not answering", "Modbus TCP off"), an inverter row or card that stopped answering says so in words as well as with its red dot, and the battery card writes "low" or "below half" next to the percentage that the bar colours.
- The Connect button of the web installer shows a focus ring when it is reached with the keyboard.
- The browser's own focus ring is kept everywhere on the dashboard and the setup portal, and nothing sticky covers a focused control.
- Risky actions ask first: a factory reset wants a typed word, a restore shows what it will change before it does it and can usually be undone, and the inverter control gates say what opening them allows.
- Nothing moves, flashes or plays sound.

## Known limitations

- **Tables have no caption,** and a missing reading outside Live and the readings lists, such as in the inverter facts, is still read as a dash. (WCAG 1.3.1)
- **Password and user name fields in the settings panels are read-only until they get the focus.** In browse mode a screen reader reads them as read-only, and a password manager does not fill them. This is deliberate: a browser that fills a saved password into a field it was not asked to fill would otherwise have it stored with the next Save of anything in that panel. (Not a WCAG AA failure: the state is reported as it is.)
- **Errors from the bridge are not tied to a field.** When the bridge itself refuses a save, its message appears once near the Save button, because the bridge's errors do not name the field. Whether each message names it in its text has not been tested. (WCAG 3.3.1)
- **Small help texts.** Help texts are 12 to 13 px at the browser's default font size. (Not a WCAG AA failure.)
- **Small targets.** Checkboxes are 13 by 13 px inside a label that can be clicked; tabs and buttons are 34 to 35 px high. That meets the 24 px minimum, not the 44 px that is easier with a tremor. (Not a WCAG AA failure.)
- **Wording.** The interface is in English only, and much of it is written for someone who knows RS485, Modbus and MQTT. Some cards explain themselves in a paragraph of 40 to 70 words next to a button that changes or deletes something. (Not a WCAG AA failure.)

## Compatibility

Heliograph is tested in a current version of Chrome on a desktop, with a phone width emulated. The dashboard and the setup portal use plain HTML, CSS and JavaScript that current versions of Edge, Firefox and Safari also support, but they have not been tested there. The web installer needs Web Serial, which only Chrome and Edge on a desktop have.

## Technologies

The interfaces rely on HTML, CSS, JavaScript and WAI-ARIA. JavaScript is required.

## Feedback

If something in Heliograph does not work for you, open an issue at <https://github.com/Timdebruijn/heliograph/issues> and say which page, which browser and which assistive technology. Heliograph is maintained by one person in spare time; there is no promised response time.

## Date

This statement was written on 8 December 2026 for v0.40.0, after the second audit, and updated for v0.40.1 and v0.41.0 with the fixes that followed it, and for v0.42.0 with the bus address screens. Changes merged after v0.42.0 have not been checked against it. It is reviewed with every release that changes the interface.
