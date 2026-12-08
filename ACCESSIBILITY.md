# Accessibility statement for Heliograph

This statement covers the three web interfaces of Heliograph: the dashboard that a bridge serves, the setup portal it serves while it has no WiFi, and the web installer on GitHub Pages. It follows the structure of the [W3C accessibility statement](https://www.w3.org/WAI/planning/statements/) and describes Heliograph v0.40.0.

## Conformance status

Heliograph is **partially conformant** with the [Web Content Accessibility Guidelines (WCAG) 2.2](https://www.w3.org/TR/WCAG22/), level AA. Partially conformant means that some parts of the content do not fully conform to the accessibility standard. Those parts are listed under [Known limitations](#known-limitations).

## How this was assessed

This is a self-evaluation. Nobody outside the project has audited Heliograph.

On 6 November 2026 the three interfaces, then v0.32.0, were audited against all 55 level A and AA criteria of WCAG 2.2: by reading the source, with automated checks (axe-core) in Chrome, with scripted keyboard walks through every tab, and with measurements of contrast and layout at 320 px, in the light and the dark theme, in forced colours and with a deuteranopia simulation. Two of its findings were fixed in v0.33.1: a "Saved." confirmation that the next repaint wiped before anyone could read it, and result messages that were shown but never announced.

On 8 December 2026 the interfaces, then v0.40.0 (commit `12bc0ec`), were audited again in the same way, now also at 768 and 1024 px and with the open states of the dashboard (the add-inverter wizard, the device editor, the MQTT and network settings) measured as well as the five tabs. It counted 15 of the 55 criteria as not met, 28 as met, 11 as not applicable and one, the wording of error messages that come from the firmware, as not tested. Most of the 15 fail in one or two places; what they are is listed below.

The dashboard was measured against the demo fleet in `tools/demo_fleet.js`, served by `tools/preview_web.py`: one single-phase inverter, one three-phase hybrid with a battery and one inverter that never answered. The setup portal was measured in its first-run mode, with no password set.

Not part of these assessments:

- a test with a real screen reader (NVDA, JAWS, VoiceOver) or with voice control;
- a test with people who rely on assistive technology;
- Safari and Firefox, and a real phone (the phone width was emulated in Chrome);
- states the demo fleet cannot show: the admin sign-in opening on its own after a refused request, a firmware update that fails, a bridge that stops answering, and a real inverter fault;
- the setup portal's reconfigure mode, for a bridge that already has a password and lost its WiFi;
- the inside of the install button on the web installer, which comes from [ESP Web Tools](https://esphome.github.io/esp-web-tools/).

## What the interface provides

- Every field has a visible label tied to it, except three selects (see below). Password fields carry the right `autocomplete` tokens, and pasting into them works.
- The settings panels are forms: Enter in a field saves, as the Save button does. The hint under a field is read with it, and the setup portal marks its required fields as required.
- The admin sign-in is a native modal dialog with a name: the focus goes to the password field, Tab stays inside the dialog, Escape closes it and the focus returns to the button that opened it. A refused password is announced.
- What an action did is announced: saving, refusing, restoring and copying, and the two settings that save the moment they change (the log level and the check for updates), go through two live regions that exist from the moment the page loads, and the same message twice is read twice. Progress of a firmware upload is a progress bar with a name and a value.
- Typing is never interrupted: the dashboard refreshes its readings up to once a second, but leaves a field that is being typed in, an open select and selected text alone.
- Text is at least 4.5 to 1 against its background in both themes. The interface follows the system's light or dark theme.
- Every view that was measured fits a window 320 px wide, which is what a desktop shows at 400 % zoom, without scrolling sideways, and nothing is cut off with the wider text spacing of WCAG 1.4.12.
- The browser's own focus ring is kept everywhere on the dashboard and the setup portal, and nothing sticky covers a focused control.
- Risky actions ask first: a factory reset wants a typed word, a restore shows what it will change before it does it and can usually be undone, and the inverter control gates say what opening them allows.
- Nothing moves, flashes or plays sound.

## Known limitations

- **The focus is lost when the dashboard redraws.** Opening or closing a panel or the add-inverter wizard (the Change buttons, "Find inverters", "Name, driver and address") puts the focus at the start of the page instead of in the panel. On Live and in the log on Health, a link or button that has the focus loses it to the next refresh, a few seconds later. Keyboard and screen reader users start again from the top. (WCAG 2.4.3)
- **No headings on the dashboard.** Card titles are bold text, so a screen reader's list of headings is empty and there is nothing to jump to. (WCAG 1.3.1, 2.4.6)
- **Switching tabs is not announced.** The tab that is open is not marked for assistive technology, the page title stays "Heliograph" on all five tabs, and the open tab is shown only by a slightly lighter background, which disappears in forced colours. (WCAG 4.1.2, 2.4.2, 1.4.1, 1.4.11)
- **Three selects without a name.** The log level and the register space on Health, and the list of networks that Scan shows in the network settings on Bridge, are read as an unnamed combo box. (WCAG 4.1.2, 3.3.2)
- **Buttons with the same name.** Each inverter has its own "Name, driver and address" and "Remove", and Bridge has two "Change" buttons, with nothing in their name that says which one they act on. Buttons that open a panel do not say whether it is open. (WCAG 2.4.6, 4.1.2)
- **Status in colour only.** The status chips at the top, the dots in the inverter rows and the red or amber edge of a card show their state by colour; some chips read the same in both states, such as "Modbus TCP · 0 clients". The single-inverter chip says "Inverter" with a green or red dot. The current step of the add-inverter wizard is shown by an amber edge. In forced colours the dots and the bars disappear. (WCAG 1.4.1, 1.4.11)
- **Faint field edges.** The border of text fields and selects is 1.2 to 1.3 to 1 against the card, in both themes, under the 3 to 1 asked for. (WCAG 1.4.11)
- **Charts without a text alternative.** The sparklines and level bars have no name; the trend a sparkline shows is not given in text. Arrows and the dash that stands for "no value" are read out as symbol names. (WCAG 1.1.1)
- **Password and user name fields in the settings panels are read-only until they get the focus.** In browse mode a screen reader reads them as read-only, and a password manager does not fill them. This is deliberate: a browser that fills a saved password into a field it was not asked to fill would otherwise have it stored with the next Save of anything in that panel. (Not a WCAG AA failure: the state is reported as it is.)
- **Changing the admin password asks once.** The setup portal asks for a new password twice; the dashboard asks once, and a typing error there locks you out until a reset on the board. (WCAG 3.3.4)
- **Errors not tied to their field.** Errors, on the dashboard and in the setup portal, appear as one message near the Save button and do not mark the field; a port of 99999 is accepted until the bridge refuses it. (WCAG 3.3.2)
- **Key and value tables without header cells.** The tables that pair a name with a value use ordinary cells for the names, and no table has a caption. (WCAG 1.3.1)
- **The status chips and the error banner** stand outside the page's landmarks, and the setup portal and the web installer have no main landmark. (WCAG 1.3.1)
- **The Connect button of the web installer** shows no focus ring. It is drawn by ESP Web Tools. (WCAG 2.4.7)
- **"Release notes"** opens a new tab without saying so. (WCAG 2.4.4)
- **One Dutch word** in an example, the placeholder "Schuur", is not marked as Dutch. (WCAG 3.1.2)
- **Three names for one thing.** The admin sign-in is called "Admin sign-in", "Unlock" and "Admin password" in different places. (WCAG 3.2.4)
- **Text sizes set in pixels.** No text follows the default font size set in the browser; zooming the page does work. Help texts are 12 to 13 px. (Not a WCAG AA failure.)
- **Small targets.** Checkboxes are 13 by 13 px inside a label that can be clicked; tabs and buttons are 34 to 35 px high. That meets the 24 px minimum, not the 44 px that is easier with a tremor. (Not a WCAG AA failure.)
- **The tab row at 400 % zoom** shows three of the five tabs; the others are reached by scrolling the row or with Tab. (Not a WCAG AA failure: the row scrolls.)
- **Wording.** The interface is in English only, and much of it is written for someone who knows RS485, Modbus and MQTT. Some cards explain themselves in a paragraph of 40 to 70 words next to a button that changes or deletes something. (Not a WCAG AA failure.)

## Compatibility

Heliograph is tested in a current version of Chrome on a desktop, with a phone width emulated. The dashboard and the setup portal use plain HTML, CSS and JavaScript that current versions of Edge, Firefox and Safari also support, but they have not been tested there. The web installer needs Web Serial, which only Chrome and Edge on a desktop have.

## Technologies

The interfaces rely on HTML, CSS, JavaScript and WAI-ARIA. JavaScript is required.

## Feedback

If something in Heliograph does not work for you, open an issue at <https://github.com/Timdebruijn/heliograph/issues> and say which page, which browser and which assistive technology. Heliograph is maintained by one person in spare time; there is no promised response time.

## Date

This statement was written on 8 December 2026 for v0.40.0, after the second audit. Changes merged after v0.40.0 have not been checked against it. It is reviewed with every release that changes the interface.
