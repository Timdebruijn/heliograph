// SPDX-License-Identifier: MIT
//
// The local web UI. Vanilla HTML/CSS/JS, no framework, no CDN -- a bridge on an isolated
// network must render fully offline, and a CDN reference would also leak that the device
// exists to a third party on every page load.
//
// Served from PROGMEM rather than LittleFS: it is a few KB, and one fewer moving part during
// OTA (a filesystem image that can be out of step with the firmware is a real failure mode).

#pragma once

#include <pgmspace.h>

namespace heliograph::web {

inline const char kIndexHtml[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Live · Heliograph</title>
<!-- The icon ships inside the page rather than as /favicon.ico, so there is no route for it: a
     browser asks for that path unless the document names an icon, and without a handler every
     load logged a 404. A data: URI costs one line in a gzipped page and no second request to a
     web task that serves one client at a time. SVG, so it stays sharp at any size.
     Square linecaps, not round: at 16 px the four diagonal rays miss the pixel grid and round
     ends anti-alias them into smudges (visible only when rasterised at 16 px, not when the SVG
     is magnified). Spaces are percent-encoded because a raw space is not legal in a URI.
     The amber sits between the palette's dark and light accents: one icon serves both themes. -->
<link rel="icon" type="image/svg+xml" href="data:image/svg+xml,%3Csvg%20xmlns='http://www.w3.org/2000/svg'%20viewBox='0%200%2016%2016'%3E%3Ccircle%20cx='8'%20cy='8'%20r='3.4'%20fill='%23e0a028'/%3E%3Cg%20stroke='%23e0a028'%20stroke-width='2'%20stroke-linecap='butt'%3E%3Cpath%20d='M8%201v2M8%2013v2M1%208h2M13%208h2M3.05%203.05l1.4%201.4M11.55%2011.55l1.4%201.4M12.95%203.05l-1.4%201.4M4.45%2011.55l-1.4%201.4'/%3E%3C/g%3E%3C/svg%3E"><style>
/* Grey surfaces; the colour is the sun's. The accent is amber and stays on the curves, the
   progress bar, the icon and the outline of a "this one" marker (update available, wizard
   step), while buttons and links stay neutral, so a control never looks like a reading.
   Warnings are orange rather than amber for the same reason: the two must not be mistaken
   for each other at a glance. */
:root{--bg:#141415;--card:#1b1b1d;--fg:#ededed;--dim:#a1a1a6;--mid:#cfcfd3;--ok:#4cc38a;--bad:#ec5d62;--warn:#f0883e;--acc:#f5b335;--line:#2c2c2f;--hair:#222224;--field:#6e6e72}
@media(prefers-color-scheme:light){:root{--bg:#fafafa;--card:#fff;--fg:#171717;--dim:#5c5c61;--mid:#3a3a3d;--ok:#15803d;--bad:#dc2626;--warn:#c2410c;--acc:#c2820f;--line:#e4e4e7;--hair:#f0f0f2;--field:#8a8a8e}}
*{box-sizing:border-box}
body{margin:0;font:0.9375rem/1.5 system-ui,-apple-system,sans-serif;background:var(--bg);color:var(--fg)}
b{font-weight:600}
/* Headings that look like the <b> or .k they replaced: screen readers get a structure to jump
   by, a sighted reader sees no change. Inline like <b>, block for the .k captions that were divs. */
h1,h2,h3,h4{display:inline;margin:0;font:inherit;font-weight:600}
h3.k,h4.k{display:block;font-weight:400}
a{color:inherit;text-decoration-color:var(--dim);text-underline-offset:2px}a:hover{text-decoration-color:currentColor}
code{font:0.75rem/1.5 ui-monospace,SFMono-Regular,Menlo,monospace}
/* --- chrome ------------------------------------------------------------------------ */
header{padding:12px 20px;border-bottom:1px solid var(--line);display:flex;gap:12px;align-items:center;flex-wrap:wrap}
header h1{font-size:1rem}
/* One row that scrolls sideways rather than wrapping: wrapped, the fifth tab takes a line of
   its own on a phone and pushes the headline wattage below the fold. */
nav{display:flex;gap:4px;padding:8px 20px;border-bottom:1px solid var(--line);overflow-x:auto;scrollbar-width:thin}
nav button{background:none;border:0;color:var(--dim);padding:6px 12px;margin:0;border-radius:6px;cursor:pointer;font:inherit;white-space:nowrap;flex:0 0 auto}
/* The active tab is told by weight and an underline too, not by colour alone: in the light theme
   its card background is white on #fafafa. An inset shadow, so the underline takes no room. */
nav button.on{background:var(--card);color:var(--fg);font-weight:600;box-shadow:inset 0 -2px 0 var(--fg)}
/* ...except at 320 px, the width a desktop shows at 400 % zoom: there the scrolling row hides two
   of the five tabs with nothing to say they are there, so they wrap. A phone is wider than this.
   In em, so a larger default text size, which widens the row, moves the line up with it. */
@media(max-width:22.4375em){nav{flex-wrap:wrap}}
.chips{display:flex;gap:12px;padding:12px 20px;border-bottom:1px solid var(--line);flex-wrap:wrap;align-items:center}
/* Same on a narrow screen while everything is fine: the status chips take one line and scroll,
   the first one -- the inverters -- always in view. Not while one is red (.alarm, set in
   paintChrome): a fault must never sit behind a swipe, so then they wrap and all show. */
@media(max-width:600px){.chips:not(.alarm){flex-wrap:nowrap;overflow-x:auto;scrollbar-width:thin}.chips:not(.alarm) .chip{white-space:nowrap;flex:0 0 auto}}
.chip{display:inline-flex;align-items:center;gap:8px;font-size:0.8125rem;color:var(--dim)}
/* One centred column for the whole page, chrome included, so the header lines up with the
   content under it. The borders still run edge to edge; only the contents are held in. */
header,nav,.chips,main{padding-inline:max(20px,calc((100% - 1040px)/2))}
main{padding-top:20px;padding-bottom:20px}
/* --- primitives -------------------------------------------------------------------- */
.card{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:16px}
.card.bad{border-color:var(--bad)}.card.warn{border-color:var(--warn)}
.stack{display:flex;flex-direction:column;gap:12px}
.dot{display:inline-block;width:8px;height:8px;border-radius:50%;flex:0 0 auto}
.dot.ok{background:var(--ok)}.dot.bad{background:var(--bad)}.dot.warn{background:var(--warn)}.dot.off{background:var(--dim)}
.tag{display:inline-block;font-size:0.75rem;padding:2px 8px;border-radius:6px;border:1px solid var(--line);color:var(--dim);white-space:nowrap}
.tag.warn{border-color:var(--warn);color:var(--warn)}.tag.bad{border-color:var(--bad);color:var(--bad)}
.dim{color:var(--dim)}.hide{display:none}.hair{border-top:1px solid var(--line);margin-top:16px;padding-top:16px}
.k{color:var(--dim);font-size:0.8125rem}
.v{font-size:1.25rem;font-weight:500;margin-top:4px;font-variant-numeric:tabular-nums}
.u{font-size:0.8125rem;color:var(--dim);font-weight:400}
.hint{font-size:0.75rem;color:var(--dim);margin-top:4px}
.between{display:flex;justify-content:space-between;align-items:baseline;gap:12px;flex-wrap:wrap}
.row{display:flex;justify-content:space-between;gap:16px;padding:4px 0}
.row span:last-child{font-variant-numeric:tabular-nums}
.row.rule{border-bottom:1px solid var(--hair)}
.tiles{display:grid;gap:12px;grid-template-columns:repeat(auto-fill,minmax(200px,1fr))}
.cols{display:grid;gap:16px;grid-template-columns:repeat(auto-fill,minmax(200px,1fr))}
.groups{display:grid;gap:20px;grid-template-columns:repeat(auto-fill,minmax(240px,1fr))}
.fact .k{font-size:0.75rem}.fact div+div{font-size:0.875rem;margin-top:2px;overflow-wrap:anywhere}
/* --- buttons and fields ------------------------------------------------------------ */
button{padding:8px 16px;border:0;border-radius:8px;background:var(--fg);color:var(--bg);font:inherit;font-weight:500;cursor:pointer;margin:0}
button:disabled,button[aria-disabled=true]{opacity:.5;cursor:default}
button.alt{background:none;border:1px solid var(--line);color:var(--fg)}
button.danger{background:var(--bad);color:var(--bg)}
button.dangerAlt{background:none;border:1px solid var(--bad);color:var(--bad)}
button.sm{padding:6px 12px;font-size:0.8125rem;font-weight:400}
button.pill{padding:4px 8px;font-size:0.75rem;border-radius:6px;font-weight:400}
button.pill.off{background:none;border:1px solid var(--line);color:var(--dim)}
/* An action that reads as a link in running text: a button, so it is announced as one and Space
   works, drawn exactly as the <a> beside it. */
button.link{background:none;border:0;padding:0;border-radius:0;color:inherit;font:inherit;text-decoration:underline;
text-decoration-color:var(--dim);text-underline-offset:2px}button.link:hover{text-decoration-color:currentColor}
.acts{display:flex;gap:8px;flex-wrap:wrap;margin-top:16px}
label{display:block;font-size:0.8125rem;color:var(--dim);margin:12px 0 4px}
label.check{display:flex;gap:8px;align-items:center;color:var(--fg);font-size:0.875rem;margin:12px 0 0}
/* --field, not --line: a field has to be found, and --line is 1.2 to 1 against the card. --field is
   the softest grey that keeps 3 to 1 against both the card and the field's own background, in both
   themes. A disabled field keeps the faint edge: it cannot be used, and need not stand out. */
input,select{width:100%;max-width:420px;padding:8px 12px;border-radius:8px;border:1px solid var(--field);background:var(--bg);color:var(--fg);font:inherit}
input[type=checkbox]{width:auto}
input.sh,select.sh{max-width:200px}
input:disabled,select:disabled{color:var(--dim);border-color:var(--line)}
select.tiny{width:auto;padding:4px 8px;border-radius:6px;font-size:0.75rem}
/* --- messages ---------------------------------------------------------------------- */
.msg{padding:12px;border-radius:8px;margin-top:12px}
.msg.err{background:color-mix(in srgb,var(--bad) 12%,transparent);border:1px solid var(--bad)}
.msg.ok{background:color-mix(in srgb,var(--ok) 12%,transparent);border:1px solid var(--ok)}
.msg.warn{background:color-mix(in srgb,var(--warn) 12%,transparent);border:1px solid var(--warn)}
.banner{margin:16px max(20px,calc((100% - 1040px)/2)) 0;background:color-mix(in srgb,var(--bad) 12%,transparent);border:1px solid var(--bad);border-radius:12px;padding:12px 16px}
.note{display:flex;align-items:center;gap:8px;margin-top:12px;padding:8px 12px;border:1px solid var(--line);border-radius:8px;font-size:0.8125rem}
.note.ok{border-color:var(--ok)}
/* --- live -------------------------------------------------------------------------- */
.hero{display:grid;grid-template-columns:repeat(auto-fit,minmax(300px,1fr));gap:24px;align-items:end}
.big{font-size:3.5rem;font-weight:500;letter-spacing:-.02em;line-height:1.05;font-variant-numeric:tabular-nums}
.bar{margin-top:8px;height:6px;background:var(--card);border:1px solid var(--line);border-radius:99px;overflow:hidden}
svg{display:block}
.totals{display:flex;gap:24px;margin-top:8px;flex-wrap:wrap}
.fleetrow{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:16px;display:flex;flex-wrap:wrap;gap:16px;align-items:center}
.fleetrow.bad{border-color:var(--bad)}
.fleetrow .name{flex:1 1 200px;min-width:0}
.fleetrow .mini{flex:0 1 150px;min-width:90px}
.fleetrow .num{flex:0 1 90px;text-align:right}
.fleetrow .num b{font-size:1.25rem;font-weight:500;font-variant-numeric:tabular-nums;display:block}
.fleetrow .when{flex:0 1 140px;text-align:right;font-size:0.8125rem}
.soc{display:flex;align-items:center;gap:16px;margin-top:12px;flex-wrap:wrap}
.soc .pct{font-size:2rem;font-weight:500;font-variant-numeric:tabular-nums}
.soc .track{flex:1 1 200px;min-width:160px}
.soc .track>.bar2{height:10px;background:var(--bg);border:1px solid var(--line);border-radius:99px;overflow:hidden}
/* --- log --------------------------------------------------------------------------- */
#logbox{background:var(--bg);border:1px solid var(--line);border-radius:8px;padding:12px;
  font:0.75rem/1.7 ui-monospace,SFMono-Regular,Menlo,monospace;white-space:pre-wrap;word-break:break-all;
  max-height:320px;overflow-y:auto;margin-top:12px}
#logbox .lw{color:var(--warn)}#logbox .le{color:var(--bad)}
table{width:100%;border-collapse:collapse;font-size:0.875rem;margin-top:8px}
td,th{text-align:left;padding:8px;border-bottom:1px solid var(--line);vertical-align:top}
th{color:var(--dim);font-weight:500;font-size:0.8125rem}
/* A row header must read like the plain cell it replaced (key/value tables, the unit-id column). */
th[scope=row]{font:inherit;color:var(--fg)}th.dim[scope=row]{color:var(--dim)}
tr:last-child th[scope=row]{border-bottom:0}
td.n,th.n{text-align:right;font-variant-numeric:tabular-nums}
tr:last-child td{border-bottom:0}
.prog{display:none;height:8px;max-width:420px;margin-top:12px;border:1px solid var(--line);border-radius:99px;overflow:hidden}
.prog>div{height:100%;width:0%;background:var(--acc)}
dialog{background:var(--card);color:var(--fg);border:1px solid var(--line);border-radius:12px;padding:20px;width:90%;max-width:340px}
dialog::backdrop{background:#000a}
/* At 400 % zoom the viewport is 256 px high, and Cancel and Sign in would sit under the window's
   edge. */
@media(max-height:320px){dialog{padding:12px;max-height:calc(100% - 8px)}dialog label{margin:4px 0 2px}dialog input{padding:6px 10px}dialog .acts{margin-top:8px}}
/* High contrast replaces backgrounds, and a background is all the dots, the upload bar and the
   level bars are drawn with: they would vanish. They keep their own colours, a dot gets an edge,
   and the open tab, otherwise only a lighter background, gets an outline. */
@media(forced-colors:active){.dot,.prog>div,.bar svg,.bar2 svg{forced-color-adjust:none}
  .dot{border:1px solid CanvasText}.prog>div{background:Highlight}nav button.on{outline:2px solid Highlight}}
/* Visually hidden, still read. The two live regions below are the page's only voice for a
   screen reader: every result message (say() with a class) and every banner goes through them. */
.sr{position:absolute;width:1px;height:1px;margin:-1px;padding:0;overflow:hidden;clip:rect(0 0 0 0);white-space:nowrap;border:0}
/* Skip link: .sr until it has keyboard focus, then a plain button-like chip in the corner. */
.skip:focus{position:fixed;top:8px;left:8px;z-index:10;width:auto;height:auto;margin:0;overflow:visible;clip:auto;padding:8px 16px;border-radius:8px;background:var(--fg);color:var(--bg)}
main:focus,h3:focus{outline:none}
</style></head><body>
<a class="skip sr" href="#main">Skip to content</a>
<div id="srs" class="sr" role="status"></div><div id="sra" class="sr" role="alert"></div>

<header><h1>Heliograph</h1>
<span id="host" class="dim" style="font-size:0.75rem"></span>
<span style="flex:1"></span>
<button id="pending" class="tag warn hide" style="cursor:pointer;background:none" onclick="goTab('bridge')"></button>
<button type="button" id="updbadge" class="tag hide" onclick="gotoUpdate()" style="background:none;font-weight:400;border-color:var(--acc);color:var(--fg)">update available</button>
<span id="ver" class="dim" style="font-size:0.75rem"></span></header>

<nav aria-label="Sections">
<button data-t="live" class="on" aria-current="page">Live</button>
<button data-t="inv">Inverters</button>
<button data-t="int">Integrations</button>
<button data-t="health">Health</button>
<button data-t="bridge">Bridge</button>
</nav>

<section aria-label="Status">
<div class="chips" id="chips"></div>
<div id="banner" class="banner hide"></div>
</section>

<main id="main" tabindex="-1">
<h2 id="tabh" class="sr">Live</h2>
<section id="live"></section>
<section id="inv" class="hide"></section>
<section id="int" class="hide"></section>
<section id="health" class="hide"></section>
<section id="bridge" class="hide"></section>
</main>

<dialog id="authdlg" aria-labelledby="authttl" aria-describedby="authwhy">
<form method="dialog">
<!-- One name for one thing: "Sign in" on the title, the button and every link that opens this
     (WCAG 3.2.4). The line under it names what asked, set by askAuth(). -->
<h2 id="authttl">Sign in as admin</h2>
<div id="authwhy" class="hint">This needs the admin password.</div>
<div id="autherr" class="msg err hide" role="alert">Not accepted. Check the username too — it is only
<b>admin</b> if you never changed it.</div>
<label for="authu">Admin username</label>
<input id="authu" autocomplete="username" autocapitalize="none" autocorrect="off"
       spellcheck="false" required value="admin">
<label for="authpw">Admin password</label>
<input id="authpw" type="password" autocomplete="current-password" required autofocus>
<div class="acts">
<!-- type=button: implicit submission picks the FIRST submit button, so a submit-type Cancel
     made Enter in the password field mean "cancel". -->
<button type="button" class="alt" onclick="this.closest('dialog').close('cancel')">Cancel</button>
<button value="ok">Sign in</button>
</div>
</form>
</dialog>

<script>
'use strict';
const $=s=>document.querySelector(s[0]==='#'||s[0]==='.'?s:'#'+s);
const esc=s=>String(s??'').replace(/[<>&"']/g,c=>({'<':'&lt;','>':'&gt;','&':'&amp;','"':'&quot;',"'":'&#39;'}[c]));
// null must never render as 0 -- that is why the firmware sends null in the first place.
// Grouped like sp(), so 36 494.1 kWh on Live matches 14 522 on Health. Only the integer part:
// the decimals are never grouped.
const fmt=(v,d=1)=>{if(v===null||v===undefined)return '—';const [i,f]=Number(v).toFixed(d).split('.');return sp(i)+(f?'.'+f:'');};
// esc() makes a URL safe to SIT in an attribute; it does not make it safe to FOLLOW.
// javascript: and data: survive HTML-escaping intact and run on click. Only http(s)
// is linked; anything else renders as plain text, which is the safe failure -- the
// reader still sees what the feed offered without the page offering to run it.
const safeUrl=u=>{if(!u)return null;  // String(null) would resolve to a link reading "null"
  try{const p=new URL(String(u),location.href).protocol;
  return p==='http:'||p==='https:'?String(u):null}catch(e){return null}};
// A missing reading is an em dash on screen; read aloud it is a pause or "em dash". The label says
// what it means. Not zero, ever -- see the rule at fmt().
const NOVAL='<span role="img" aria-label="no value">—</span>';
const nv=t=>t==='—'?NOVAL:esc(t);
const sp=n=>String(n).replace(/\B(?=(\d{3})+(?!\d))/g,'\u2009');
const up=s=>s<3600?Math.floor(s/60)+' m':s<86400?(s/3600).toFixed(1)+' h':Math.floor(s/86400)+' d '+Math.round(s%86400/3600)+' h';
const kb=b=>b===null||b===undefined?'—':sp(Math.round(b/1024))+' kB';
// esp_reset_reason_t, in enum order (ESP-IDF esp_system.h). A code past the end prints as one.
const RESETS=['unknown','power-on','reset pin','software restart','crash','interrupt watchdog',
  'task watchdog','other watchdog','deep sleep','brownout','SDIO','USB','JTAG','eFuse error',
  'power glitch','CPU lockup'];
// An OTA ends in esp_restart(), so the chip reports a plain software restart. The boot
// breadcrumb says better: previous_firmware is what ran before this boot, and when it differs
// from what runs now, this boot was the update.
// Only on code 3 -- a USB flash resets differently.
const why=(r,d)=>{
  if(r===null||r===undefined)return '—';
  const was=d.previous_firmware, now=(d.firmware_version||'').split(' ')[0];
  if(r===3&&was&&now&&was!==now)return 'update from '+was;
  return Number.isInteger(r)&&RESETS[r]||'code '+r;
};

let tab='live', panel=null, logFilter='all', logPaused=false;
let S=null;              // last /api/v1/status
let cfg=null, drivers=null;
const devCache={}, measCache={};

const TABS=[...document.querySelectorAll('nav button')].map(b=>b.dataset.t);
document.querySelectorAll('nav button').forEach(b=>b.onclick=()=>goTab(b.dataset.t));
function goTab(name){
  tab=name;panel=null;
  document.querySelectorAll('nav button').forEach(x=>{
    const on=x.dataset.t===name;
    x.classList.toggle('on',on);
    // The tab bar is one document: aria-current says where we are, the heading and the title
    // say it again to a screen reader and in the browser's tab strip.
    if(on){x.setAttribute('aria-current','page');$('#tabh').textContent=x.textContent;document.title=x.textContent+' · Heliograph'}
    else x.removeAttribute('aria-current');
  });
  TABS.forEach(t=>$('#'+t).classList.toggle('hide',t!==name));
  paint();refresh();
}
/// Opens/closes an in-card panel. One at a time: two open forms on one screen is how a value
/// gets typed into the wrong section.
function togglePanel(id){
  const next=panel===id?null:id;
  // Closing takes the control that closed it (Cancel, or the toggle itself) away with the
  // panel's markup, so the focus goes back to the button that opened it. See keepFocus below.
  focusNext=panel&&next===null?toggleFor(panel):null;
  panel=next;devDraft=null;paint();
}

// ---------------- keeping the keyboard focus ----------------
// Every repaint replaces innerHTML, and the element that had the focus goes with it: the browser
// drops the focus to <body>, and a keyboard or screen-reader user starts again from the top of
// the page. There are many innerHTML sites, so instead of teaching each one to put the focus
// back, one observer notices the moment it is lost and moves it to the same control in the new
// markup.
// "The same" is decided by what survives a repaint -- an id, a data-act/data-val pair, an inline
// handler or a real href -- and not by the label, which does not: "Change" becomes "Close" in
// the very repaint that drops the focus. A control that went away for good (Save or Cancel in
// a panel that closed) hands the focus to the button that opens that panel.
//
// Only focus lost to a repaint counts. Focus the reader gave up -- a click on plain text, or a
// browser that does not focus buttons on click -- clears focusWas (see the focusout listener),
// or the next repaint would pull the focus back onto a control they had left.
let focusWas=null, focusNext=null, lastPanel=null;
const toggleFor=id=>b=>b.getAttribute('data-act')==='panel'&&b.getAttribute('data-val')===id;
function sameControl(el){
  const tag=el.tagName, act=el.getAttribute('data-act'), val=el.getAttribute('data-val'),
    on=el.getAttribute('onclick'), href=el.getAttribute('href');
  if(el.id)return b=>b.id===el.id;
  if(act)return b=>b.tagName===tag&&b.getAttribute('data-act')===act&&b.getAttribute('data-val')===val;
  if(on)return b=>b.tagName===tag&&b.getAttribute('onclick')===on;
  if(href&&href!=='#')return b=>b.tagName===tag&&b.getAttribute('href')===href;
  return null;
}
const inView=el=>!!el&&el.getClientRects().length>0;
function keepFocus(){
  // A disclosure button says whether its panel is open. Set here rather than in each template,
  // so a toggle added later cannot forget it.
  document.querySelectorAll('[data-act="panel"]').forEach(b=>
    b.setAttribute('aria-expanded',String(b.getAttribute('data-val')===panel)));
  if(panel)lastPanel=panel;
  // Taken now, whatever happens below: a focusNext left over from a close that did not lose the
  // focus must not steer some later, unrelated repaint.
  const next=focusNext, was=focusWas;
  focusNext=null;
  if(!was||(was.isConnected&&inView(was))||document.activeElement!==document.body)return;
  if(document.querySelector('dialog[open]'))return;  // a modal manages its own focus
  const same=sameControl(was);
  // Nothing to recognise it by -- the off-screen textarea a copy uses, say. Leave the focus be.
  if(!same&&!next)return;
  const find=match=>match?[...document.querySelectorAll('a,button,input,select,textarea,[tabindex]')]
    .find(b=>match(b)&&inView(b)):null;
  // Last resort is the tab's own button, never <body>: from there Tab leads into the tab.
  const to=find(next)||find(same)||(lastPanel?find(toggleFor(lastPanel)):null)||
    find(b=>b.matches('nav button')&&b.dataset.t===tab);
  if(to)to.focus({preventScroll:true});
}
document.addEventListener('focusin',e=>{focusWas=e.target});
// Checked a task later, not in the handler: Chrome fires focusout while it removes the focused
// node, when that node still counts as connected. By the next task the observer has run and a
// removed node reads as removed; a node still in the page with the focus on <body> was let go of.
document.addEventListener('focusout',e=>{
  const t=e.target;
  if(!e.relatedTarget)setTimeout(()=>{
    if(focusWas===t&&t.isConnected&&document.activeElement===document.body)focusWas=null},0);
});
new MutationObserver(keepFocus).observe(document.body,{childList:true,subtree:true});

// Attribute-borne DATA, never attribute-borne CODE. The browser HTML-decodes an attribute
// value before the JS parser compiles an inline handler, so a quote that esc() turned into
// &#39; is a quote again by the time it runs -- and a device id here is driverId + '-' +
// the serial number the inverter reported over RS485, filtered only to printable ASCII. An
// apostrophe in it would close the handler's string and run whatever followed, in the admin's
// authenticated session, with the Basic-auth token in sessionStorage.
//
// data-* values are read back with getAttribute, which yields the decoded string and never
// executable text, so the same bytes are inert. One delegated listener on document also
// survives every innerHTML repaint, which per-element handlers do not.
//
// tools/check_web_js.py fails the build if ${...} appears inside an on* attribute: the shape is
// what is unsafe, so the shape is what is banned.
document.addEventListener('click',e=>{
  const t=e.target.closest('[data-act]');
  if(!t)return;
  const a=t.getAttribute('data-act'), v=t.getAttribute('data-val')||'';
  if(a==='panel')togglePanel(v);
  else if(a==='tab-panel'){goTab(t.getAttribute('data-tab'));togglePanel(v)}
  else if(a==='remove-extra')removeExtraAt(Number(v));
  else if(a==='save-device')saveDevice(Number(v));
  else if(a==='log-filter'){logFilter=v;loadLogs(true)}
  else if(a==='ba')baAct(v);
  else if(a==='wiz-pick')wizPick(v,JSON.parse(t.getAttribute('data-opts')||'{}'));
});
// Enter in a settings field saves, as in any form: the browser clicks the panel's Save button
// itself (its first button without type="button"), and this keeps the page from navigating.
// novalidate on the forms: the browser's own bubbles are not read in this page's language and
// vanish on their own; the check below says it in the panel's message instead.
document.addEventListener('submit',e=>{if(e.target.matches('form[data-form]'))e.preventDefault()});
// A Save stops here, before the request, when it would send something already known to be
// wrong: an option still on "— choose —", or a field the browser can tell is out of range (a
// port of 99999). The field is marked invalid, tied to the panel's message and focused, so
// nobody has to guess which of ten fields the message means. Capture phase, so it runs before
// the button's own onclick; preventDefault also stops the submit that Enter in a field causes.
// What the bridge itself refuses still comes back as one message: its errors name no field.
const fieldName=f=>{const l=document.querySelector(`label[for="${f.id}"]`);return l?l.textContent.trim():'This field'};
const pickWhy=f=>`Choose a value for ${fieldName(f)} first. It cannot be detected, and the wrong one gives believable but wrong readings.`;
function badField(box){
  for(const f of box.querySelectorAll('input,select')){
    if(f.disabled)continue;
    const name=fieldName(f);
    if(f.matches('[data-mustpick]')&&f.value==='')return [f,pickWhy(f)];
    // A field typed twice so a typo cannot lock anyone out (the admin password).
    if(f.dataset.same&&f.value!==$('#'+f.dataset.same).value)return [f,'The two passwords do not match.'];
    const v=f.validity;
    if(v.valid)continue;
    if(v.badInput||v.stepMismatch)return [f,`${name} must be a whole number.`];
    if(v.rangeUnderflow||v.rangeOverflow)return [f,`${name} must be ${f.min&&f.max?`between ${f.min} and ${f.max}`:f.max?`at most ${f.max}`:`at least ${f.min}`}.`];
    return [f,`${name}: ${f.validationMessage}`];
  }
  return null;
}
document.addEventListener('click',e=>{
  const b=e.target.closest('button');
  if(!b||b.type!=='submit')return;
  const box=b.id==='wz_go'?$('#wz_opts'):b.closest('form[data-form]');
  const bad=box&&badField(box);
  if(!bad)return;
  e.preventDefault();e.stopImmediatePropagation();
  markBad(...bad,b.id==='wz_go'?$('#wz_note'):box.querySelector('.msg'));
},true);
/// Says in `m` what is wrong with field `f`, ties the two together and moves the focus there.
function markBad(f,why,m){
  // Not through say(): moving the focus reads this as the field's description, and announcing
  // it as well would read it twice. Unless the focus is already there -- Enter pressed in the
  // wrong field itself -- where focus() moves nothing and nothing would be read.
  if(m){m.className='msg err';m.textContent=why;m.dataset.for=f.id;f.dataset.errmsg=m.id;
    const d=(f.getAttribute('aria-describedby')||'').split(' ').filter(Boolean);
    if(!d.includes(m.id))f.setAttribute('aria-describedby',[...d,m.id].join(' '))}
  f.setAttribute('aria-invalid','true');
  if(document.activeElement===f)announce(why,true);else f.focus();
}
// Editing the marked field takes the mark off, and its tie to the message. The message itself
// is hidden only while it is still about this field: a save result may have replaced it since.
const unmarkField=f=>{if(!f.getAttribute||f.getAttribute('aria-invalid')!=='true')return;
  f.removeAttribute('aria-invalid');
  const mid=f.dataset.errmsg, m=mid&&$('#'+mid);delete f.dataset.errmsg;
  if(m&&m.dataset.for===f.id){delete m.dataset.for;m.classList.add('hide')}
  const keep=(f.getAttribute('aria-describedby')||'').split(' ').filter(x=>x&&x!==mid);
  if(keep.length)f.setAttribute('aria-describedby',keep.join(' '));else f.removeAttribute('aria-describedby')};
// A field typed twice is fixed by editing either one, so editing the first unmarks the second.
const unmark=e=>{const f=e.target;unmarkField(f);
  const twin=f.id&&document.querySelector(`[data-same="${f.id}"]`);if(twin)unmarkField(twin)};
document.addEventListener('input',unmark);document.addEventListener('change',unmark);
// A hint is read with the field it explains. Paired by position -- the hint right after its
// field, or after the checkbox label holding it -- so no template has to carry ids for it. A
// hint hidden when it is drawn is skipped, because a description is read even from a hidden
// element; one shown later without a redraw stays unpaired, and no panel does that today.
let hintSeq=0;
function describeHints(root){
  root.querySelectorAll('.hint').forEach(h=>{
    const prev=h.previousElementSibling;
    const f=prev&&(prev.matches('input,select,textarea')?prev:prev.matches('label.check')?prev.querySelector('input'):null);
    if(!f||f.hasAttribute('aria-describedby')||h.classList.contains('hide')||h.style.display==='none')return;
    if(!h.id)h.id='hint'+(++hintSeq);
    f.setAttribute('aria-describedby',h.id);
  });
}
new MutationObserver(ms=>{new Set(ms.map(m=>m.target)).forEach(t=>{if(t.isConnected)describeHints(t)})})
  .observe(document.body,{childList:true,subtree:true});

// ---------------- admin auth ----------------
// fetch() never raises the browser's Basic-auth dialog: a 401 is just a 401. So ask once, keep
// it for the tab only, and send the header ourselves.
function authHeader(){const c=sessionStorage.getItem('hg_auth');return c?{'Authorization':'Basic '+c}:{}}
function clearAuth(){sessionStorage.removeItem('hg_auth')}
let authPrompt=null;
// The button that was just pressed, so the sign-in says what asked for it: a window that opens
// unannounced on "Add one by hand" leaves you guessing what it wants (WCAG 3.3.2). Used once and
// for three seconds, so a sign-in that a timer raises later is not pinned on an earlier click. A
// tab never asks for a password, and a checkbox or select that does is not a button: both leave
// no name, and the line stays generic rather than naming the wrong thing.
let pressed=null;
document.addEventListener('click',e=>{const b=e.target.closest&&e.target.closest('button');
  if(b&&!b.closest('dialog,nav'))pressed={name:(b.getAttribute('aria-label')||b.textContent).replace(/[→\s]+/g,' ').trim(),t:Date.now()}},true);
document.addEventListener('change',()=>{pressed=null},true);
async function askAuth(retry){
  if(authPrompt){if(retry){$('#autherr').classList.remove('hide');$('#authpw').setAttribute('aria-describedby','autherr')}return authPrompt}
  const remembered=sessionStorage.getItem('hg_user');
  authPrompt=new Promise(resolve=>{
    const d=$('#authdlg'),p=$('#authpw'),un=$('#authu'),err=$('#autherr');
    un.value=remembered||'admin';
    // A retry after a refused password keeps the line it had: the same request is asking again.
    if(!retry){
      const what=pressed&&Date.now()-pressed.t<3000&&pressed.name;pressed=null;
      $('#authwhy').textContent=what?`“${what}” needs the admin password.`:'This needs the admin password.';
    }
    err.classList.toggle('hide',!retry);
    // Described by the error only while it shows: a description is read even from a hidden
    // element, so a permanent reference would greet every first sign-in with "Not accepted".
    if(retry)p.setAttribute('aria-describedby','autherr');else p.removeAttribute('aria-describedby');
    p.value='';d.returnValue='';
    d.onclose=()=>{
      const u=un.value.trim()||'admin';
      const ok=d.returnValue==='ok'&&p.value!=='';
      // UTF-8, not btoa()'s Latin-1: the firmware compares the UTF-8 bytes it stored, so a
      // password with é/ë/ü could otherwise never authenticate.
      if(ok){
        sessionStorage.setItem('hg_auth',
          btoa(String.fromCharCode(...new TextEncoder().encode(u+':'+p.value))));
        sessionStorage.setItem('hg_pending',u);
      }
      p.value='';resolve(ok);
    };
    d.showModal();
  });
  try{return await authPrompt}finally{authPrompt=null}
}
// Only promote a username a request has actually proven, so the next prompt offers the last
// name the device accepted rather than the last one typed.
function rememberUser(){const u=sessionStorage.getItem('hg_pending');if(u)sessionStorage.setItem('hg_user',u)}
const authCancelled=()=>({ok:false,status:0,cancelled:true,
  json:async()=>({error:{code:'cancelled',message:'Sign-in cancelled.'}}),text:async()=>'',
  headers:{get:()=>null}});
// No answer at all: the bridge rebooted mid-request, the WiFi dropped, or the timeout below ran
// out. fetch() REJECTS then, which no caller handles, so it is answered like authCancelled(): as
// a failed response every caller already handles, worded for the case that matters -- a save or
// restore the bridge may well have applied before it restarted. The advice to check whether a
// change took effect is given only for a request that could have made one.
const noAnswer=(e,write)=>'No answer from the bridge ('+(e&&e.name==='TimeoutError'?'timed out':'connection lost')+
  ').'+(write?' If it was restarting, reload in about 30 s and check whether the change took effect.':'');
const unreachable=(e,write)=>({ok:false,status:0,networkError:true,why:noAnswer(e,write),
  json:async()=>({error:{code:'unreachable',message:noAnswer(e,write)}}),text:async()=>'',
  headers:{get:()=>null}});
const httpWhy=r=>r.cancelled?'sign-in cancelled':r.networkError?r.why:'HTTP '+r.status;
// timeoutMs bounds each request on its own: a single AbortSignal would also count the time
// someone spends typing into the password dialog between the two fetches. 30 s by default -- a
// half-dead WiFi socket can otherwise hold a request open for minutes -- which is far above
// anything the bridge takes to answer, a WiFi scan and a restore included.
async function authFetch(url,{timeoutMs=30000,...opts}={}){
  const go=()=>fetch(url,{...opts,headers:{...(opts.headers||{}),...authHeader()},
    signal:AbortSignal.timeout(timeoutMs)}).catch(e=>unreachable(e,(opts.method||'GET')!=='GET'));
  if(!sessionStorage.getItem('hg_auth')&&!await askAuth(false))return authCancelled();
  const used=sessionStorage.getItem('hg_auth');
  let r=await go();
  if(r.status===401){
    // Only discard what THIS request used: two tabs can be in flight with the same bad
    // credentials, and the second 401 must not wipe the ones just accepted.
    if(sessionStorage.getItem('hg_auth')===used){
      clearAuth();
      if(!await askAuth(true))return authCancelled();
    }
    r=await go();
  }
  // Only an answer that got past the password check proves the credentials. A 429 auth_locked
  // never looked at them, so it must not promote an unproven username either.
  // Nor does no answer at all.
  if(!r.networkError&&r.status!==401&&r.status!==429)rememberUser();
  return r;
}
async function getJson(url){
  // A timeout, because refresh() runs one pass at a time: a reply that never comes (a
  // half-dead WiFi socket can hang for minutes) would otherwise hold that pass open and freeze
  // every tab. 10 s is several times the slowest /status measured on the prod bridge.
  const r=await fetch(url,{signal:AbortSignal.timeout(10000)});
  // fetch does not reject on 5xx, and the error body is valid JSON -- rendering it would
  // fabricate a device with undefined everything, or a measurement count of 0, which reads as a
  // wrong register map.
  if(!r.ok)throw new Error('HTTP '+r.status);
  return r.json();
}

// ---------------- session history for the sparkline ----------------
// The bridge stores no time series and gains no endpoint for this. Samples come from the
// /api/v1/status payload the page already fetches, and live in sessionStorage so a reload keeps
// the curve. Capped, so a tab left open for a week cannot grow without bound.
//
// Each sample's time is kept beside it (histT), because the curve is headed with where it
// starts: at most 720 samples, one per poll, cover an hour or two of this page being open, not
// a day. Values and times are stored as ONE item, so a save cannot keep one half.
const HMAX=720;
let hist={}, histT={};
try{const h=JSON.parse(sessionStorage.getItem('hg_hist2')||'null');
  if(h&&typeof h.v==='object'&&h.v&&typeof h.t==='object'&&h.t){hist=h.v;histT=h.t}}catch(e){}
let histSaveDue=0;
/// The bridge-uptime second each series last took a sample from, so a poll goes on the curve once.
///
/// /status is fetched on every poll AND at least every 5 s between them (stateWantsRefresh), and
/// recording on every fetch would put a 10 s poll on the curve twice: a flat step per reading,
/// half the span the 720 samples should cover, and a Live tab rebuilt every 5 s. `up - ago`
/// names the poll a row comes from.
function newPoll(key,up,ago){
  if(up==null||ago==null)return true;   // older firmware, or no poll yet: sample as before
  const at=up-ago;
  // Both are whole seconds rounded down on the bridge, so one poll reads as `at` or
  // at+1 and anything under 2 s apart is taken as the same poll. A 1-2 s poll interval is then
  // sampled every other poll or so; still one point per real reading, never a repeat.
  if(polledAt[key]!=null&&Math.abs(at-polledAt[key])<2)return false;
  polledAt[key]=at;
  return true;
}
const polledAt={};
function record(key,watts,now=Date.now()){
  if(watts===null||watts===undefined)return;
  const a=hist[key]||(hist[key]=[]);
  // Values without times beside them (saved by a page from before histT) start over: a curve
  // whose span is unknown would carry the wrong heading for as long as the tab stays open.
  if(!Array.isArray(histT[key])||histT[key].length!==a.length){a.length=0;histT[key]=[]}
  a.push(Math.round(watts));
  histT[key].push(now);
  if(a.length>HMAX){a.splice(0,a.length-HMAX);histT[key].splice(0,histT[key].length-HMAX)}
}
function saveHist(){
  const now=Date.now();
  if(now<histSaveDue)return;
  histSaveDue=now+20000;
  try{sessionStorage.setItem('hg_hist2',JSON.stringify({v:hist,t:histT}));sessionStorage.removeItem('hg_hist')}catch(e){}
}
/// Where the curve for `key` starts, as a heading: "Since 14:05", "Since yesterday 23:40".
/// "Recent" when its times are not known. A start, not a span: the x-axis is samples, and a tab
/// hidden for an hour records nothing for that hour -- "Last 1 h 5 min" over ten minutes of
/// samples would be a span the curve does not have; "Since 14:05" is true either way.
function histSpan(key,now=Date.now()){
  const t=histT[key];
  if(!t||t.length<2||!(t[0]>0))return 'Recent';
  const d=new Date(t[0]);
  const day=d.toDateString()===new Date(now).toDateString()?'':'yesterday ';
  return 'Since '+day+String(d.getHours()).padStart(2,'0')+':'+String(d.getMinutes()).padStart(2,'0');
}
/// An SVG polyline of one history series. Below two points it says so instead of drawing: a
/// single sample is a dot pretending to be a trend.
///
/// A LINE, never a filled area, and there is no option to make it one. An area implies
/// integrating from zero across a whole span, and this series starts whenever the page was
/// opened: filling it draws a vertical wall at the left edge and a cliff at the right, neither
/// of which is a reading.
///
/// The horizontal axis is SAMPLES, not time. Refreshes are event-driven while the bridge's
/// event stream is up, so the spacing follows the poll, and a gap in the readings shortens the
/// curve rather than flattening it.
function spark(key,w,h,opts={}){
  const a=hist[key]||[];
  // Two readings make a line, and a new tab starts with none (the curve lives in this tab's
  // sessionStorage), so say why the chart is empty rather than look broken. No promise of WHEN:
  // a sleeping or silent inverter records nothing (record() skips null watts). The fleet rows
  // are 34 px high and 90-150 px wide, where only the short word fits.
  if(a.length<2)return `<div class="hint" style="height:${h}px">${h<50?'Collecting…':'No line yet: this tab draws it from its own readings, and needs two.'}</div>`;
  const max=Math.max(...a,1)*1.08, pad=2;
  const pts=a.map((y,i)=>((i/(a.length-1))*w).toFixed(1)+','+(h-pad-(y/max)*(h-pad)).toFixed(1));
  // The curve says what the numbers did; the label says the same in two values.
  const lab=`Output trend, from ${sp(Math.round(a[0]))} W to ${sp(Math.round(a[a.length-1]))} W over the last ${a.length} readings`;
  return `<svg class="spark" role="img" aria-label="${esc(lab)}" width="100%" height="${h}" viewBox="0 0 ${w} ${h}" preserveAspectRatio="none">
    <polyline points="${pts.join(' ')}" fill="none" stroke="${opts.stroke||'var(--acc)'}" stroke-width="${opts.weight||2}" stroke-linejoin="round"></polyline>
    ${opts.base?`<line x1="0" y1="${h-1}" x2="${w}" y2="${h-1}" stroke="var(--line)" stroke-width="1"></line>`:''}
  </svg>`;
}
function bar(pct,colour){
  return `<div class="bar"><svg aria-hidden="true" width="100%" height="6" viewBox="0 0 100 6" preserveAspectRatio="none">
    <rect x="0" y="0" width="${Math.max(0,Math.min(100,pct)).toFixed(1)}" height="6" fill="${colour||'var(--acc)'}"></rect></svg></div>`;
}
/// Where a state of charge stops being comfortable. Named because they are a judgement, not a
/// measurement, and a reader should find them stated once.
const SOC_LOW=20, SOC_HALF=50;
/// The charge bar's colour, which follows the LEVEL and not the charging direction: "how much is
/// left" and "which way is it going" are different questions, and the direction has its own line.
///
/// Unknown is not empty: an unknown state of charge draws a rect of zero width, so the fill is
/// invisible either way, and what separates "we were not told" from "critically low" on screen is
/// the em dash the percentage renders instead of a 0. The branch still returns the neutral
/// colour, because var(--bad) for a value nobody supplied would be wrong wherever it ends up.
function socColour(pct){
  if(pct===null||pct===undefined)return 'var(--dim)';
  return pct<SOC_LOW?'var(--bad)':pct<SOC_HALF?'var(--warn)':'var(--ok)';
}
/// The same bands in words, beside the percentage: under deuteranopia red, orange and green are
/// one olive, so the colour alone tells nobody which band they are in. Empty for unknown.
function socWord(pct){
  if(pct===null||pct===undefined)return '';
  return pct<SOC_LOW?'low':pct<SOC_HALF?'below half':'';
}

// ---------------- canonical measurements ----------------
// Label, group and decimals per id ('flag' for open/closed, 'yesno' for yes/no). Order here IS the order on screen.
// Units are NOT here -- they arrive with each reading, so only one place decides what a watt is
// called.
// A new id in measurement.h without a row here is caught by tools/check_measurement_ids.py.
const MEAS=[
  ['ac.power.total','AC power','H',0],
  ['energy.today','Today','H',2],
  ['energy.total','Total','H',1],
  ['battery.soc','State of charge','H',0],
  ['ac.phase_l1.voltage','Voltage L1','AC',1],
  ['ac.phase_l2.voltage','Voltage L2','AC',1],
  ['ac.phase_l3.voltage','Voltage L3','AC',1],
  ['ac.phase_l1.current','Current L1','AC',1],
  ['ac.phase_l2.current','Current L2','AC',1],
  ['ac.phase_l3.current','Current L3','AC',1],
  ['ac.phase_l1.power','Power L1','AC',0],
  ['ac.phase_l2.power','Power L2','AC',0],
  ['ac.phase_l3.power','Power L3','AC',0],
  ['ac.frequency','Frequency','AC',2],
  ['dc.mppt_1.voltage','MPPT 1 voltage','DC / MPPT',1],
  ['dc.mppt_1.current','MPPT 1 current','DC / MPPT',1],
  ['dc.mppt_1.power','MPPT 1 power','DC / MPPT',0],
  ['dc.mppt_2.voltage','MPPT 2 voltage','DC / MPPT',1],
  ['dc.mppt_2.current','MPPT 2 current','DC / MPPT',1],
  ['dc.mppt_2.power','MPPT 2 power','DC / MPPT',0],
  ['dc.mppt_3.voltage','MPPT 3 voltage','DC / MPPT',1],
  ['dc.mppt_3.current','MPPT 3 current','DC / MPPT',1],
  ['dc.mppt_3.power','MPPT 3 power','DC / MPPT',0],
  ['dc.mppt_4.voltage','MPPT 4 voltage','DC / MPPT',1],
  ['dc.mppt_4.current','MPPT 4 current','DC / MPPT',1],
  ['dc.mppt_4.power','MPPT 4 power','DC / MPPT',0],
  ['dc.mppt_5.voltage','MPPT 5 voltage','DC / MPPT',1],
  ['dc.mppt_5.current','MPPT 5 current','DC / MPPT',1],
  ['dc.mppt_5.power','MPPT 5 power','DC / MPPT',0],
  ['dc.power.total','DC power total','DC / MPPT',0],
  ['battery.power','Power','Battery',0],
  ['battery.charge_power','Charging','Battery',0],
  ['battery.discharge_power','Discharging','Battery',0],
  ['battery.voltage','Voltage','Battery',1],
  ['battery.current','Current','Battery',1],
  ['battery.temperature','Temperature','Battery',1],
  ['battery.energy_charged','Energy charged','Battery',2],
  ['battery.energy_discharged','Energy discharged','Battery',2],
  ['battery.port_1.soc','Port 1 state of charge','Battery',0],
  ['battery.port_1.power','Port 1 power','Battery',0],
  ['battery.port_1.voltage','Port 1 voltage','Battery',1],
  ['battery.port_1.current','Port 1 current','Battery',1],
  ['battery.port_1.temperature','Port 1 temperature','Battery',1],
  ['battery.port_2.soc','Port 2 state of charge','Battery',0],
  ['battery.port_2.power','Port 2 power','Battery',0],
  ['battery.port_2.voltage','Port 2 voltage','Battery',1],
  ['battery.port_2.current','Port 2 current','Battery',1],
  ['battery.port_2.temperature','Port 2 temperature','Battery',1],
  ['grid.import_power','Importing','Grid',0],
  ['grid.export_power','Exporting','Grid',0],
  ['grid.power','Net flow','Grid',0],
  ['grid.connected','Grid relay','Grid','flag'],
  ['inverter.fault','Fault','Device','yesno'],
  ['inverter.error_words_changed','Error words changed','Device','yesno'],
  ['load.power','House load','Grid',0],
  ['inverter.temperature','Temperature','Device',1],
  ['inverter.operating_hours','Operating hours','Device',0],
];
const LABEL={};for(const [id,label,,dec] of MEAS)LABEL[id]={label,dec};
/// A channel is shown when the payload carries its KEY, not when it carries a value: a present
/// key means "this inverter has this", a null value means "not right now". Filtering on the
/// value makes rows appear and vanish as readings go stale.
function shown(m,id){return m&&m[id]!==undefined}
/// Counters that do not stop being true when the inverter goes quiet: what it produced today,
/// in its life, how long it has run. A stale reading carries its value as `last_value` beside a
/// null `value`; for these -- and ONLY these -- the page shows it, marked, instead of a dash.
/// Power, voltage and current are what the inverter is doing NOW, and a number from before it
/// went to sleep would read as current.
const CUMULATIVE=new Set(['energy.today','energy.total','inverter.operating_hours',
  'battery.energy_charged','battery.energy_discharged']);
function held(m,id){
  const r=m&&m[id];
  return !!r&&CUMULATIVE.has(id)&&(r.value===null||r.value===undefined)&&r.last_value!=null;
}
/// Attribute for the element showing a held reading: dimmed, and says why on hover.
function heldAttr(m,id){
  return held(m,id)?' style="color:var(--dim)" title="Last known value: the inverter is not answering"':'';
}
/// What to call a held energy.today. It resets at midnight, so from 00:00 until the inverter
/// wakes the held figure is the LAST day it reported, not today's: `f` is the device row, whose
/// last reply says which day that was.
function todayWord(m,f,now=Date.now()){
  if(!held(m,'energy.today')||!f||f.last_successful_poll_seconds_ago==null)return 'today';
  const then=new Date(now-f.last_successful_poll_seconds_ago*1000);
  return then.toDateString()===new Date(now).toDateString()?'today':'last reported day';
}
/// A fleet row's energy today: the live value, or once the inverter is quiet its last one
/// (`last_energy_today_kwh`), marked `held`. `today` is false when that last reply was on an earlier
/// day: energy.today resets at midnight, so it is not today's figure any more.
function rowToday(f,now=Date.now()){
  if(f.energy_today_kwh!=null)return {v:f.energy_today_kwh,held:false,today:true};
  if(f.last_energy_today_kwh==null)return {v:null,held:false,today:true};
  const ago=f.last_successful_poll_seconds_ago;
  const today=ago!=null&&new Date(now-ago*1000).toDateString()===new Date(now).toDateString();
  return {v:f.last_energy_today_kwh,held:true,today};
}
/// The fleet hero's energy with quiet inverters' last counters counted in, and how many of each
/// sum are held. A held "today" from an earlier day stays out: that inverter has not started
/// today. The firmware's `totals` stay the strict answering-now sums; this is the page's reading.
function fleetEnergy(fleet,now=Date.now()){
  const e={today:null,todayN:0,todayHeld:0,total:null,totalHeld:0};
  for(const f of fleet){
    const t=rowToday(f,now);
    if(t.v!=null&&t.today){e.today=(e.today||0)+t.v;e.todayN++;if(t.held)e.todayHeld++}
    // The rows carry only `last_energy_total_kwh` (the firmware's `energy_total_kwh` is in `totals`),
    // so a row is held when it is not answering, not when a field the row never has is missing.
    if(f.last_energy_total_kwh!=null){e.total=(e.total||0)+f.last_energy_total_kwh;if(!(f.online&&f.data_valid&&!f.data_stale))e.totalHeld++}
  }
  return e;
}
function reading(m,id){
  const r=m[id];if(!r)return '—';
  const d=(LABEL[id]||{}).dec??1;
  const v=held(m,id)?r.last_value:r.value;
  if(v===null||v===undefined)return '—';
  if(d==='yesno')return v?'Yes':'No';
  return d==='flag'?(v?'Closed':'Open'):(fmt(v,d)+' '+(r.unit||'')).trim();
}
/// The detail groups for one device's measurement map. Empty groups are not rendered: a heading
/// over nothing is an empty card in a different shape.
function groupsFor(m,skipHeadline){
  const seen=new Set();let html='';
  for(const [,,group] of MEAS){
    if(seen.has(group))continue;
    if(group==='H'&&skipHeadline)continue;
    seen.add(group);
    const rows=MEAS.filter(([id,,g])=>g===group&&shown(m,id))
      .map(([id,label])=>`<div class="row rule"><span class="dim">${esc(label)}</span><span${heldAttr(m,id)}>${nv(reading(m,id))}${held(m,id)?' <span class="tag">last known</span>':''}</span></div>`);
    if(rows.length)html+=`<div><h3 class="k" style="margin-bottom:6px">${esc(group==='H'?'Headline':group)}</h3>${rows.join('')}</div>`;
  }
  return html?`<div class="groups">${html}</div>`:'';
}

// An inverter that answered earlier and went quiet at dusk while producing next to nothing has
// switched off for the night: a PV inverter runs on its own panels and goes dark with them. That
// is the normal state for half of every day, so it is grey, not red -- a red alarm every evening
// is one people learn to ignore, and then they miss the real one.
//
// Three conditions, each closing a way to hide a real fault behind the grey:
// - the last reading (last_ac_power_w; the live ac_power_w is null by then) was below 50 W, so an
//   inverter that dropped out at real output is red at any hour;
// - it went quiet in the evening or the night (from 15:00 until 04:00), so a dull-noon dropout at
//   low output is red too;
// - and the grey ends at 10:00 the next morning. An inverter that has not woken by then has not
//   slept through the night: it tripped, or lost its cable, or never stopped answering in the
//   first place (a hybrid on its battery stays on the bus all night). It goes red then, which is
//   when its absence starts to cost production.
// Never answered stays red throughout: there is no reading to judge.
// Fixed hours and threshold in the browser's clock, no sun position or latitude. Far
// north in winter an inverter may stop before 15:00 and show red until it wakes.
const ASLEEP_BELOW_W=50, DUSK_FROM_H=15, NIGHT_UNTIL_H=4, WAKE_BY_H=10;
// Never pass this to filter() or map() bare: they hand it the array index as `now`, and the
// clock test then runs in 1970 -- a noon dropout counted as asleep in the header while its own
// row said otherwise. Wrap it: fleet.filter(f=>asleep(f)).
function asleep(f,now=Date.now()){
  if(!f||f.online||f.last_successful_poll_seconds_ago==null||f.last_ac_power_w==null||
     Math.abs(f.last_ac_power_w)>=ASLEEP_BELOW_W)return false;
  const q=new Date(now-f.last_successful_poll_seconds_ago*1000), h=q.getHours();
  if(h>=NIGHT_UNTIL_H&&h<DUSK_FROM_H)return false;
  const wake=new Date(q);wake.setHours(WAKE_BY_H,0,0,0);
  if(wake<=q)wake.setDate(wake.getDate()+1);
  return now<wake;
}
function quietSince(f,now=Date.now()){
  const t=new Date(now-f.last_successful_poll_seconds_ago*1000);
  const day=t.toDateString()===new Date(now).toDateString()?'':'yesterday ';
  return 'since '+day+String(t.getHours()).padStart(2,'0')+':'+String(t.getMinutes()).padStart(2,'0');
}
// The colour for a set of inverters: green when all answer, grey when every one missing is asleep,
// red otherwise. One function for the header and the hero, so the two cannot disagree.
function fleetVerdict(answering,expected,sleeping){
  return answering===expected?'ok':answering+sleeping===expected?'off':'bad';
}

// ---------------- header, chips, banner ----------------
function paintChrome(){
  if(!S)return;
  const b=S.bridge, d=S.device, fleet=S.devices||[], tot=S.totals||{};
  const answering=tot.devices_answering??0;
  const expected=b.devices_configured??(tot.devices_polled??fleet.length);
  const multi=isFleet(S);
  // location.hostname when the payload does not carry one: this is a label, and the address the
  // page was reached at is never wrong for it.
  $('#host').textContent=b.hostname?b.hostname+'.local':location.hostname;
  $('#ver').textContent='v'+b.firmware_version;
  const chip=(cls,text)=>`<span class="chip"><span class="dot ${cls}"></span>${text}</span>`;
  // Green means ALL of them are answering; anything less is red, unless every one missing is
  // asleep (above), which is grey. An orange "some" is a state you learn to ignore. With one
  // device this is the header it has always been, stale tag included.
  const sleeping=fleet.filter(f=>asleep(f)).length;
  const inv=multi
    ?chip(fleetVerdict(answering,expected,sleeping),
       `Inverters ${esc(answering)}/${esc(expected)} answering`+(sleeping?` · ${esc(sleeping)} asleep`:''))
    // Orange, not red, and no stale/no-data tags: a bridge nobody has configured is not failing
    // at anything. It wants attention, which is what orange says, and the wiring alarm belongs
    // to a bus somebody has actually connected.
    :neverConfigured()?chip('warn','No inverter set up yet')
    :asleep(fleet[0])?chip('off','Inverter asleep '+esc(quietSince(fleet[0])))
    :chip(d.online?'ok':'bad',(d.online?'Inverter online':'Inverter not answering')+(d.data_stale?' <span class="tag">stale</span>':'')+
       (d.data_valid?'':' <span class="tag">no data</span>'));
  const chipsEl=$('#chips');
  chipsEl.innerHTML=inv+
    chip(b.wifi_connected?'ok':'bad','WiFi '+(b.wifi_rssi_dbm!=null?b.wifi_rssi_dbm+' dBm':'not connected'))+
    chip(b.mqtt_connected?'ok':'off',b.mqtt_connected?'MQTT to '+esc((cfg&&cfg.mqtt&&cfg.mqtt.host)||'broker'):'MQTT off')+
    chip(b.modbus_listening?'ok':'off',b.modbus_listening?'Modbus TCP · '+(b.modbus_clients??0)+' clients':'Modbus TCP off');
  chipsEl.classList.toggle('alarm',!!chipsEl.querySelector('.dot.bad'));
  // One line that must be visible from any tab: a configured device is not running. Detail
  // stays on the Inverters tab; this only says look there.
  const problems=(b.device_problems||[]).length, started=b.devices_started;
  const el=$('#banner');
  if(bootChanged){
    el.innerHTML='<div><b>The bridge restarted.</b> This page still shows it as it was before. <button type="button" class="link" onclick="reloadHere()">Reload</button></div>';
    showBanner(el,false);
  }else if(b.devices_configured!==undefined&&started!==undefined&&(problems||started<b.devices_configured)){
    el.innerHTML=`<div><b>${esc(started)} of ${esc(b.devices_configured)} configured inverters started.</b></div>
      <div style="color:var(--mid);font-size:0.875rem;margin-top:4px">The other inverters answer on this bus, so the bridge and the line speed are fine — which narrows it down.
      <button type="button" class="link" onclick="goTab('inv')">Three things to check <span aria-hidden="true">→</span></button></div>`;
    showBanner(el,false);
  }else{el.classList.add('hide');delete el.dataset.said}
}

// ---------------- Live ----------------
/// Whether this bridge is a fleet, decided in ONE place, for the headline layout and the
/// sparkline's source alike. Decided separately, a bridge with two inverters configured and one
/// not yet answering would draw one inverter's output under an "all inverters stacked" heading,
/// and the series would switch source mid-curve when the second one started replying, showing a
/// step that never happened.
function isFleet(s){
  const tot=s.totals||{}, fleet=s.devices||[];
  const polled=tot.devices_polled??fleet.length;
  const expected=(s.bridge||{}).devices_configured??polled;
  return expected>1||polled>1;
}
/// True when nobody has ever told this bridge what it is connected to.
///
/// The setup portal saves a network and an admin password and nothing else, so `driver.id`
/// stays empty on a bridge that has just been provisioned. The firmware then starts its
/// highest-priority driver anyway -- something has to be polled -- and that device never
/// answers, because no inverter has been chosen, let alone wired.
///
/// Without this the first screen after setup would accuse the owner of a wiring fault (three
/// named causes, A/B swapped at the top) for a bus they have not touched yet. The diagnosis is
/// right for a bridge someone has connected something to and wrong for one still in its box, and
/// the two look identical from the poll results alone -- the difference is only in the config.
///
/// False while cfg is still loading, and that is deliberate: "we have not asked yet" must not
/// flash a first-run panel at somebody with four working inverters.
function neverConfigured(){
  if(!cfg||!S)return false;
  if(((cfg.driver||{}).id||'')||((cfg.additional_devices||[]).length))return false;
  // AND nothing is answering. An empty driver.id is a legitimate, documented setting -- "let
  // the firmware pick the highest-priority driver" -- so a bridge wired to the inverter that
  // driver happens to serve works perfectly with this field never filled in. Reading the config
  // alone would hide a working fleet behind "no inverter set up yet".
  if((S.totals||{}).devices_answering)return false;
  return (S.device||{}).last_successful_poll_seconds_ago==null;
}
/// The one thing to do next, said once and shown wherever the reader happens to be.
/// `here` is true when the Inverters tab is drawing it. That tab already carries the heading
/// and is already where the second button would send you, so it gets neither -- a card that
/// repeats the title above it and offers to take you where you are reads like a bug.
function firstRunCard(here){
  return `<div class="card" style="margin-top:20px">
    ${here?'':'<h3 style="display:block;font-size:1rem">No inverter set up yet</h3>'}
    <div class="hint" style="margin-top:6px">The bridge is on your network and reachable — that
      part is done. What it does not know yet is what is on the other end of the RS485 pair.</div>
    <div class="hint" style="margin-top:8px">Wire A, B and ground to the inverter first, then let
      the bridge look for it. Discovery listens at each driver's own line speed and reports what
      answered; nothing is written to the inverter and nothing is changed until you confirm.</div>
    <div class="acts"><button data-act="${here?'panel':'tab-panel'}" data-tab="inv" data-val="wiz">Find my inverter</button>
      ${here?'':'<button class="alt" onclick="goTab(\'inv\')">Open the Inverters tab</button>'}</div>
  </div>`;
}
function paintLive(){
  if(!S)return;
  // Before anything else: a bridge nobody has configured has no production to lead with, and a
  // headline dash over an empty page is not an answer to "what now".
  if(neverConfigured()){setLive(firstRunCard(false));return}
  const b=S.bridge, d=S.device, m=S.measurements||{}, fleet=S.devices||[], tot=S.totals||{};
  const expected=b.devices_configured??(tot.devices_polled??fleet.length);
  const multi=isFleet(S);
  let h='';
  if(multi){
    const answering=tot.devices_answering??0;
    const sleeping=fleet.filter(f=>asleep(f)).length;
    const short=answering!==expected, dark=fleetVerdict(answering,expected,sleeping)==='off';
    // With a quiet inverter's last counters in, when there are any; otherwise the bridge's totals.
    const fe=fleetEnergy(fleet), anyHeld=fe.todayHeld||fe.totalHeld;
    const eToday=anyHeld?fe.today:tot.energy_today_kwh, eTodayN=anyHeld?fe.todayN:tot.energy_today_devices;
    const eTotal=anyHeld?fe.total:tot.energy_total_kwh;
    h+=`<div class="hero">
      <div>
        <h3 class="k">Output now · all inverters</h3>
        <div style="display:flex;align-items:baseline;gap:8px;margin-top:2px">
          <span class="big">${tot.ac_power_w==null?NOVAL:esc(sp(Math.round(tot.ac_power_w)))}</span><span style="font-size:1.25rem" class="dim">W</span></div>
        <div class="hint" style="margin-top:2px${short&&!dark?';color:var(--bad)':''}">${
          dark?`${esc(answering)} of ${esc(expected)} inverters answering · ${esc(sleeping)} asleep`
          :short?`${esc(answering)} of ${esc(expected)} inverters answering — this total is short`
               :`${esc(expected)} of ${esc(expected)} inverters answering`}</div>
      </div>
      <div>
        <div class="between"><span class="k">${esc(histSpan('all'))} · all inverters stacked</span><span class="hint" style="margin:0">recorded by this browser while open</span></div>
        ${spark('all',460,76,{base:true})}
        <div class="totals">
          <div><div class="v">${nv(fmt(eToday,2))}<span class="u"> kWh</span></div><div class="hint">today${
            eTodayN!==expected?', '+esc(eTodayN??0)+' of '+esc(expected)+' reporting':''}${fe.todayHeld?' · '+esc(fe.todayHeld)+' last known':''}</div></div>
          <div><div class="v">${eTotal==null?NOVAL:esc(sp(Math.round(eTotal)))}<span class="u"> kWh</span></div><div class="hint">lifetime${fe.totalHeld?' · '+esc(fe.totalHeld)+' last known':''}</div></div>
        </div>
      </div></div>`;
  }else{
    const now=(m['ac.power.total']||{}).value;
    const rated=b.rated_power_w||null;   // not sent today: no bar until the bridge does
    // ac.power.total is the AC side of the inverter, not the panels. On a plain PV inverter the
    // two are the same thing; on a hybrid, at night, that power comes out of the battery, and
    // a label saying "production" would show battery discharge as solar. Same battery test as the
    // battery card below, so the two cannot disagree. The fleet hero above sums every device,
    // hybrids included, so it never says production at all.
    const heroLabel=shown(m,'battery.soc')||shown(m,'battery.power')?'Inverter output now':'Producing now';
    h+=`<div class="hero">
      <div>
        <h3 class="k">${heroLabel}</h3>
        <div style="display:flex;align-items:baseline;gap:8px;margin-top:2px">
          <span class="big">${now==null?NOVAL:esc(sp(Math.round(now)))}</span><span style="font-size:1.25rem" class="dim">W</span></div>
        ${rated&&now!=null?bar(now/rated*100)+`<div class="hint">${Math.round(now/rated*100)}% of this inverter's ${esc(sp(rated))} W</div>`:''}
        <div class="hint">${d.online?'Last reply '+agoSpan(fleet[0]?fleet[0].id:d.id)+' s ago'
          :asleep(fleet[0])?'Asleep '+esc(quietSince(fleet[0]))+' — normal after sunset'
          :'<span style="color:var(--bad)">not replying</span>'}${
          S.status_text?' · '+esc(S.status_text):''}</div>
      </div>
      <div>
        <div class="between"><span class="k">${esc(histSpan('all'))}</span><span class="hint" style="margin:0">recorded by this browser while open</span></div>
        ${spark('all',460,72,{base:true})}
        <div class="totals">
          <div><div class="v"${heldAttr(m,'energy.today')}>${nv(reading(m,'energy.today'))}</div><div class="hint">${todayWord(m,fleet[0])}${held(m,'energy.today')?' · last known':''}</div></div>
          <div><div class="v"${heldAttr(m,'energy.total')}>${nv(reading(m,'energy.total'))}</div><div class="hint">lifetime${held(m,'energy.total')?' · last known':''}</div></div>
          ${shown(m,'inverter.temperature')?`<div><div class="v">${nv(reading(m,'inverter.temperature'))}</div><div class="hint">inverter</div></div>`:''}
        </div>
      </div></div>`;
  }
  // Battery, when any device reports one. Direction is carried by an ARROW as well as a colour,
  // so it survives a reader who cannot tell red from green, and the sign of the number never
  // has to be decoded.
  //
  // EITHER channel brings the card up, not both. Profiles are added a TOML row at a time, so a
  // half-mapped one is an ordinary intermediate state: a contributor who maps the power register
  // before the SoC block sees the card with "— %" where the number goes, which says what is
  // missing; requiring both would show nothing and read as "batteries are not supported".
  const batts=multi?fleet.filter(f=>f.battery_soc_pct!=null||f.battery_power_w!=null)
                   :(shown(m,'battery.soc')||shown(m,'battery.power')?[{single:true}]:[]);
  for(const f of batts){
    const soc=f.single?(m['battery.soc']||{}).value:f.battery_soc_pct;
    const p=f.single?(m['battery.power']||{}).value:f.battery_power_w;
    // Unknown power is not idle. A half-mapped profile reports a state of charge and no power;
    // reading that as "idle, 0 W" tells the owner the battery is doing nothing, which nobody
    // measured. It shows as "—", with no direction.
    const unknownP=p==null;
    const idle=!unknownP&&Math.round(Math.abs(p))===0;
    const state=unknownP?'unknown':idle?'idle':(p>0?'charging':'discharging');
    // Direction, not level -- the bar below answers the other question. Up and green is the
    // battery gaining; down is it giving back, in the neutral text colour, NOT red: a battery
    // running the house at night is doing its job, and a card that is red every evening teaches
    // people to ignore red. Red on this card belongs to the bar, for a level that is low.
    //
    // The arrow shows the state of charge moving, NOT the direction of power flow. Those are
    // opposites at the terminals -- current goes INTO a battery that is charging. One of the two
    // has to lose, and a reader looking at a percentage is asking which way that number is heading.
    const dirColour=state==='charging'?'var(--ok)':state==='discharging'?'var(--mid)':'var(--dim)';
    const arrow=state==='charging'?'\u2191':state==='discharging'?'\u2193':'';
    const rows=f.single
      ?MEAS.filter(([id,,g])=>g==='Battery'&&shown(m,id)).map(([id,label])=>
        `<div class="fact"><div class="k">${esc(label)}</div><div${heldAttr(m,id)}>${nv(reading(m,id))}${held(m,id)?' · last known':''}</div></div>`).join('')
      // Nothing for a fleet row: its one reading, the power, is already the line above the bar
      // ("discharging at 1 240 W"), and a second "1 240 W out" below it said it twice.
      :'';
    h+=`<div class="card" style="margin-top:20px">
      <div class="between"><h3 class="k">Battery${f.single?'':' · '+esc(f.label||f.id)}</h3>
        <div style="font-size:0.8125rem;color:${dirColour}" title="${esc(state)}">${arrow?`<span aria-hidden="true">${arrow}</span>`:''} ${esc(unknownP?'power —':idle?'idle':state+' at '+fmt(Math.abs(p),0)+' W')}</div></div>
      <div class="soc">
        <div style="display:flex;align-items:baseline;gap:6px"><span class="pct">${esc(fmt(soc,0))}</span><span class="dim" style="font-size:1rem">%</span>${socWord(soc)?`<span style="font-size:0.875rem">${socWord(soc)}</span>`:''}</div>
        <div class="track"><div class="bar2"><svg aria-hidden="true" width="100%" height="8" viewBox="0 0 100 8" preserveAspectRatio="none">
          <rect x="0" y="0" width="${Math.max(0,Math.min(100,Number(soc)||0))}" height="8" fill="${socColour(soc)}"></rect></svg></div>
          <div class="between hint" style="margin-top:4px"><span>empty</span><span>full</span></div></div>
      </div>
      ${rows?`<div class="cols" style="margin-top:16px">${rows}</div>`:''}
      <div class="hint" style="margin-top:12px"><span aria-hidden="true">↑</span> filling, <span aria-hidden="true">↓</span> running on stored sun. The bar is the level and not the direction; under ${SOC_LOW}% it is marked <i>low</i>, under ${SOC_HALF}% <i>below half</i>.</div>
    </div>`;
  }
  if(multi){
    h+='<div class="stack" style="margin-top:20px">';
    for(const f of fleet){
      const answering=f.online&&f.data_valid&&!f.data_stale, zz=!answering&&asleep(f);
      const ago=f.last_successful_poll_seconds_ago, rt=rowToday(f);
      const when=(ago===null||ago===undefined)?'<span style="color:var(--bad)">never answered</span>'
        :zz?`<span class="dim">asleep ${esc(quietSince(f))} · last ${esc(sp(Math.round(f.last_ac_power_w)))} W</span>`
        :`<span class="dim">${answering?'replied':!f.online?'not answering — last reply':f.data_stale?'stale — replied':'no data — last reply'} ${agoSpan(f.id)} s ago</span>`;
      h+=`<div class="fleetrow${answering||zz?'':' bad'}">
        <div class="name">
          <div style="display:flex;align-items:center;gap:8px"><span class="dot ${answering?'ok':zz?'off':'bad'}"></span><h3>${esc(f.label||f.id)}</h3></div>
          ${f.label?`<div class="hint" style="margin-top:2px">${esc(f.id)}</div>`:''}
        </div>
        <div class="mini">${spark('d:'+f.id,150,34,{weight:1.5,stroke:answering?'var(--acc)':'var(--dim)'})}</div>
        <div class="num"><b>${f.ac_power_w==null?NOVAL:esc(sp(Math.round(f.ac_power_w)))}</b><span class="k" style="font-size:0.75rem">W now</span></div>
        <div class="num"><b${rt.held?' style="color:var(--dim)" title="Last known value: the inverter is not answering"':''}>${fmt(rt.v,2)}</b><span class="k" style="font-size:0.75rem">${rt.held?(rt.today?'kWh last known':'kWh last day'):'kWh today'}</span></div>
        <div class="when">${when}</div>
      </div>`;
    }
    h+='</div>';
    const each=(cfg&&cfg.polling?cfg.polling.interval_seconds:10)*fleet.length;
    h+=`<div class="hint" style="margin-top:12px">One bus, one poll interval: with ${esc(fleet.length)} inverters each is read about every ${esc(each)} s. Every number above is that inverter's own last reply, never an average.</div>`;
    // The detail groups belong to ONE inverter -- s.measurements is the first device's -- so
    // presenting them as the bridge's would be the lie the fleet totals exist to avoid.
    const g=groupsFor(m,true);
    if(g)h+=`<div class="hair"><div class="between"><h3 class="k">Detail · ${esc((fleet[0]&&(fleet[0].label||fleet[0].id))||'first inverter')}</h3>
      <button type="button" class="link" onclick="goTab('inv')">every inverter's own readings <span aria-hidden="true">→</span></button></div>${g}</div>`;
  }else{
    const g=groupsFor(m,true);
    if(g)h+=`<div style="margin-top:20px">${g}</div>
      <div class="hint" style="margin-top:12px">Only what this driver declares it can read. A driver that reports no battery shows no battery, rather than a row of dashes.</div>`;
  }
  setLive(h);
}
// A refresh can come up to once a second while the event stream runs, whether or not anything on
// the tab changed. The markup is its own signature, so identical markup is left alone. (A
// selection on the tab holds the timer's repaint back: see readerIsBusy.)
function setLive(html){
  const el=$('#live');
  drawIfChanged('live',html,()=>{el.innerHTML=html});
  tickAges();
}
/// "N s ago" for a device's last reply, as an empty placeholder that tickAges() fills in.
///
/// The bridge says how long ago the inverter replied AS OF the fetch, and /status is fetched at
/// most every 5 s between polls, so a number in the markup would look frozen and then jump. The
/// page adds the time since the fetch, once a second, in place, like the bridge clock.
function agoSpan(id){return `<span data-ago="${esc(id)}"></span>`}
function tickAges(){
  if(!S)return;
  // Stops counting 15 s after the last fetch, with the clock: a silent bridge must not look
  // alive. Still FILLS the span after that, so a markup rewrite never leaves it blank.
  const el=$('#live'), since=Math.max(0,Math.min(Date.now()-sAt,15000));
  for(const e of el.querySelectorAll('[data-ago]')){
    const f=(S.devices||[]).concat(S.device?[S.device]:[]).find(x=>x.id===e.dataset.ago);
    const a=f&&f.last_successful_poll_seconds_ago;
    e.textContent=a==null?'—':Math.floor(a+since/1000);
  }
}

/// The Inverters cards' "replied N s ago", ticked the same way from this page's own per-device
/// fetch. Counting stops at INV_STALE_MS, which is where the card switches to "no answer from the
/// bridge" anyway; a span drawn after that still gets a number.
function tickInvAges(){
  const now=Date.now();
  for(const e of $('#inv').querySelectorAll('[data-ago]')){
    const id=e.dataset.ago, a=(devCache[id]||{}).last_successful_poll_seconds_ago;
    const since=Math.max(0,Math.min(now-(invFetchedAt[id]||now),INV_STALE_MS));
    e.textContent=a==null?'—':Math.floor(a+since/1000);
  }
}

// ---------------- Inverters ----------------
let invBusy=false, invNextMs=0, invIds=[], invPass=null;
// When this page last got each device's own answer, and whether a pass has since tried and
// failed to get it. A failed pass leaves what is on screen, so "replied 3 s ago" would stay
// frozen while the bridge is silent. Age alone is not the test: the copy also ages while another
// tab is in front, and a pass that has not run yet is not a bridge that did not answer.
const invFetchedAt={}, invMissed={}, INV_STALE_MS=15000;
// How long a card has been showing an old answer because the bridge did not give a new one; 0 when
// it is current, never fetched, or simply not asked again yet.
function invHeldMs(id,now){
  return invMissed[id]&&invFetchedAt[id]?Math.max(0,now-invFetchedAt[id]):0;
}
// Identity and capabilities are fixed by the driver at boot and never change while the firmware
// runs, so they are cached ACROSS refreshes instead of costing a request per inverter every pass.
const capsCache={};
async function loadInverters(force){
  // Rate-limited independently of what triggered it: refresh() runs on a timer AND on every SSE
  // state event, and this tab costs 1+3N requests on the board that is also driving the bus.
  const now=Date.now();
  if(invPass){
    // A person's action (force) landing while a background pass is out. That pass may have read
    // the list before the save, and its paint would then be the last word, with the row just
    // added missing for another five seconds. Wait for the pass, then run one of our own; a
    // timer call has nothing to add and leaves.
    if(!force)return;
    await invPass;
    return loadInverters(true);
  }
  if(!force&&now<invNextMs)return;
  invBusy=true;invNextMs=now+5000;
  invPass=(async()=>{
    // Marked as missed only once the pass has FAILED, and only the devices it did not get to: the
    // ones before a failure halfway down are fresh. Marking them up front would paint "no answer"
    // on every card while a healthy pass is still under way.
    const passStart=Date.now();
    try{
      invIds=((await getJson('/api/v1/devices')).devices)||[];
      for(const id in invFetchedAt)if(!invIds.includes(id)){delete invFetchedAt[id];delete invMissed[id]}
      for(const id of invIds){
        // Sequential, not parallel: N devices is N handlers on the web task.
        devCache[id]=await getJson('/api/v1/devices/'+encodeURIComponent(id));
        measCache[id]=(await getJson('/api/v1/devices/'+encodeURIComponent(id)+'/measurements')).measurements||{};
        invFetchedAt[id]=Date.now();invMissed[id]=false;
        if(capsCache[id]===undefined){
          try{capsCache[id]=await getJson('/api/v1/devices/'+encodeURIComponent(id)+'/capabilities')}
          catch(e){capsCache[id]=null}
        }
      }
    }catch(e){
      // Leave what is on screen -- one failed request must not wipe a page being read -- but
      // say which of it this pass could not refresh.
      for(const id of invIds)if(!(invFetchedAt[id]>=passStart))invMissed[id]=true;
    }
  })();
  try{await invPass}finally{invPass=null;invBusy=false}
  // `force` means a person just did something -- saved a device, removed one, added a row --
  // and the result is the whole point of the repaint. Without it this is the five-second
  // refresh arriving, which must yield to an open panel and a busy reader (see readerIsBusy)
  // rather than tear the page out from under someone using a control on it. paint() has the
  // same split, but this path repaints on its own, so it needs the guard too.
  if(tab==='inv'&&(force||(!readerIsBusy()&&!panel)))paintInverters(!force);
}
function shapeOf(caps){
  if(!caps)return '—';
  return `${caps.phase_count} phase, ${caps.mppt_count} MPPT (solar input${caps.mppt_count===1?'':'s'}), ${caps.has_battery?'battery':'no battery'}`;
}
/// `timer` is true for the refresh arriving, false (or absent) for a repaint somebody's action
/// asked for. Only the timer skips identical markup: other code updates parts of this tab in
/// place (the wizard, a recording's progress), and an action expects the tab drawn from scratch.
function paintInverters(timer){
  if(!S){return}
  const b=S.bridge, problems=b.device_problems||[];
  const configured=b.devices_configured??invIds.length;
  let h=`<div class="between">
    <div><div style="font-size:1rem;font-weight:600">${neverConfigured()?'No inverter set up yet'
      :`${esc(invIds.length)} inverter${invIds.length===1?'':'s'} polled${
        configured!==invIds.length?` of ${esc(configured)} configured`:''}`}</div>
      <div class="hint">All on the onboard RS485 bus, polled in turn. Up to ${esc(b.max_devices||8)}.</div></div>
    <div class="acts" style="margin:0">
      <button data-act="panel" data-val="wiz">${panel==='wiz'?'Close':'Find inverters'}</button>
      <button class="alt" onclick="addExtra()">Add one by hand</button>
    </div></div>`;
  if(panel==='wiz')h+=`<div class="card" style="margin-top:12px" id="wizcard">${wizardHtml()}</div>`;

  // The diagnosis: the three causes of a silent device, in the order they actually happen, each
  // with the test that settles it.
  const silent=invIds.filter(id=>(devCache[id]||{}).last_successful_poll_seconds_ago==null);
  // A bridge nobody has configured yet is silent for a reason that has nothing to do with its
  // wiring, so it gets the invitation rather than the diagnosis. Everything below is written
  // for someone who HAS connected an inverter and is not getting a reply from it.
  if(neverConfigured()){
    h+=firstRunCard(true);
  }else if(problems.length||configured!==invIds.length||silent.length){
    const who=silent.map(id=>esc((devCache[id]||{}).label||id)).join(', ');
    h+=`<div class="card bad" style="margin-top:12px">
      <h3>${silent.length?who+(silent.length===1?' has':' have')+' never replied':'Not every configured inverter started'}</h3>
      ${problems.length?`<ul style="margin:8px 0 0 20px;color:var(--dim);font-size:0.8125rem">${problems.map(p=>`<li>${esc(p)}</li>`).join('')}</ul>`
        :`<div class="hint">Started at boot, so the driver was built — it is the bus reply that is missing.${
          invIds.length>silent.length?' The others answer on this bus, so the bridge and the line speed are fine.':''}</div>`}
      <div class="stack" style="margin-top:16px">
        <div style="border:1px solid var(--line);border-radius:8px;padding:12px 16px">
          <div class="between"><h4>1 · Two inverters on the same address</h4>
            <button class="alt sm" onclick="startDiscovery(true)">Sweep addresses 1–9 and 247</button></div>
          <div class="hint">Two units left on one address answer together and destroy each other's replies. The sweep reports which address each unit actually answers at — that is the check, and it takes about a minute. Polling stops while it runs.</div>
        </div>
        <div style="border:1px solid var(--line);border-radius:8px;padding:12px 16px">
          <div class="between"><h4>2 · A and B swapped</h4>
            <button class="alt sm" data-act="panel" data-val="cap">${panel==='cap'?'Close':'Record the raw bus'}</button></div>
          <div class="hint">The single most common cause, and swapping them back cannot damage anything — sometimes labelled D+ / D−. A recording with bytes but no valid checksum means the line speed is wrong instead; one with nothing at all points back at the wiring. Connect the ground too: without a shared reference the bus can stay silent however the data wires are arranged.</div>
          ${panel==='cap'?captureHtml():''}
        </div>
        <div style="border:1px solid var(--line);border-radius:8px;padding:12px 16px">
          <div class="between"><h4>3 · Termination in the wrong place</h4>
            <span class="hint" style="margin:0">no test — check the jumpers</span></div>
          <div class="hint">120 Ω belongs at the <b>two ends of the chain</b>, not on every device. A middle unit with its jumper still closed loads the bus, and the one that drops out is usually the one furthest from the bridge.</div>
        </div>
      </div></div>`;
  }

  // Nothing configured means nothing to list. The firmware still starts its default driver --
  // something has to be polled -- but showing that placeholder in red as "never answered"
  // would contradict the invitation above it.
  h+='<div class="stack" style="margin-top:16px">';
  for(const id of (neverConfigured()?[]:invIds)){
    const dev=devCache[id]||{}, m=measCache[id]||{}, caps=capsCache[id];
    const ident=dev.identity||{}, drv=dev.driver||{};
    const ago=dev.last_successful_poll_seconds_ago;
    // Asleep is judged on the /status row: only that one carries the last reading.
    const row=(S&&S.devices||[]).find(x=>x.id===id), zz=asleep(row);
    // This page's copy first: when the bridge has not answered for it lately, every number on
    // the card -- "replied N s ago" included -- is from then, and the reader has to know.
    const held=invHeldMs(id,Date.now());
    const live=held>INV_STALE_MS?`<span style="color:var(--warn)">no answer from the bridge for ${esc(Math.round(held/1000))} s — showing what it said then</span>`
      :ago==null?'<span style="color:var(--bad)">never answered</span>'
      :zz?`<span class="dim">asleep ${esc(quietSince(row))} — normal after sunset</span>`
      // Offline before stale: the firmware sets both together once an inverter stops answering,
      // and "stale" alone undersells a device that is gone.
      :!dev.online?`<span class="dim">not answering — last reply ${agoSpan(id)} s ago</span>`
      :dev.data_stale?`<span class="dim">stale — last reply ${agoSpan(id)} s ago</span>`
                     :`<span class="dim">${!dev.data_valid?'no data — last reply':'replied'} ${agoSpan(id)} s ago</span>`;
    const count=Object.keys(m).length;
    h+=`<div class="card${ago==null?' bad':''}">
      <div class="between">
        <div style="display:flex;align-items:center;gap:8px">
          <span class="dot ${ago!=null&&dev.online&&dev.data_valid&&!dev.data_stale?'ok':zz?'off':'bad'}"></span>
          <h3>${esc(dev.label||id)}</h3>
          ${drv.support_level?`<span class="tag">${esc(drv.support_level)}</span>`:''}
        </div>
        <span style="font-size:0.8125rem">${live}</span>
      </div>
      <div class="cols" style="margin-top:16px">
        <div class="fact"><div class="k">Driver</div><div>${esc(drv.display_name||ident.driver_id||'—')}</div></div>
        <div class="fact"><div class="k">Model</div><div>${esc(ident.manufacturer||'—')} ${esc(ident.model||'')}</div></div>
        <div class="fact"><div class="k">Serial</div><div>${esc(ident.serial_number||'—')}</div></div>
        <div class="fact"><div class="k">Shape</div><div>${esc(shapeOf(caps))}</div></div>
      </div>
      ${!dev.label?`<div class="hint" style="margin-top:12px">Id <code>${esc(id)}</code> — this is what the API, the MQTT topics and the Modbus unit mapping use.</div>`:''}
      <div class="acts">
        <button class="alt sm" data-act="panel" data-val="m:${esc(id)}" aria-label="${esc(panel==='m:'+id?'Hide readings':`All ${count} reading${count===1?'':'s'}`)} of ${esc(dev.label||id)}">${panel==='m:'+id?'Hide readings':`All ${esc(count)} reading${count===1?'':'s'}`}</button>
        <button class="alt sm" data-act="panel" data-val="s:${esc(id)}" aria-label="${panel==='s:'+id?'Close settings':'Name, driver and address'} of ${esc(dev.label||id)}">${panel==='s:'+id?'Close settings':'Name, driver and address'}</button>
        ${baButton(slotOf(id),dev.label||id)}
      </div>
      ${panel==='m:'+id?`<div class="hair">
        <div class="hint" style="margin:0 0 8px">Everything this driver declares it can read. A channel is listed because the inverter has it; an em dash means it has it but is not reporting a value right now.
        ${count<6?' <b>A handful of readings where a dozen were expected is the wrong-register-map tell.</b>':''}</div>
        ${groupsFor(m,false)||'<div class="dim">Nothing published yet.</div>'}
        ${caps&&(caps.write||[]).length===0?'<div class="hint">No controls are offered for this device: its driver or profile has no setpoint it can serve here. See Access &amp; safety for the switches that gate control.</div>':''}
      </div>`:''}
      ${panel==='s:'+id?deviceForm(slotOf(id)):''}
      ${panel==='a:'+slotOf(id)?`<div class="hair" id="ba_box">${baHtml(panel)}</div>`:''}
    </div>`;
  }

  // Rows that are in the configuration but did not start: added since the last restart. They
  // have no device id, so they get no card above; each gets one here, with a way to edit or
  // remove it without a reboot.
  if(!neverConfigured()){
    const extras=(cfg&&cfg.additional_devices)||[];
    // Claimed slots, straight from the bridge: counting started devices or matching driver ids
    // misplaces rows, see slotOf().
    const claimed=new Set(invIds.map(id=>(devCache[id]||{}).config_slot)
                                .filter(v=>typeof v==='number'));
    for(let i=0;i<extras.length;i++){
      if(claimed.has(i+1))continue;  // this row has a device of its own
      const e=extras[i], addr=addressOf(e.driver_id,e.options);
      const drv=((drivers&&drivers.drivers)||[]).find(x=>x.id===e.driver_id);
      // The same form a running inverter gets, on the same configuration row: a pending row is
      // where the settings are most likely still wrong, and it must be correctable before the
      // restart.
      h+=`<div class="card" style="border-color:var(--warn)">
        <div class="between"><div><h3>${esc(e.label||'Inverter '+(i+2))}</h3>
          <span class="tag warn">starts after a restart</span></div>
          ${panel==='x:'+i?'':`<button class="dangerAlt sm" data-act="remove-extra" data-val="${i}" aria-label="Remove ${esc(e.label||'Inverter '+(i+2))}">Remove</button>`}</div>
        <div class="hint">${esc((drv&&drv.display_name)||e.driver_id||'no driver chosen')}${
          addr?' · address '+esc(addr):''} — added to the configuration, not polled yet. Correct it
          here before the restart if anything is off, or remove it.</div>
        <div class="acts">
          <button class="alt sm" data-act="panel" data-val="x:${i}" aria-label="${panel==='x:'+i?'Close settings':'Name, driver and address'} of ${esc(e.label||'Inverter '+(i+2))}">${panel==='x:'+i?'Close settings':'Name, driver and address'}</button>
          ${baButton(i+1,e.label||'Inverter '+(i+2))}
        </div>
        ${panel==='x:'+i?deviceForm(i+1):''}
        ${panel==='a:'+(i+1)?`<div class="hair" id="ba_box">${baHtml(panel)}</div>`:''}
      </div>`;
    }
  }
  h+='</div>';

  // Bus and polling. One card, because the interval and the line are the same subject: both
  // decide what happens on the wire, and both need a restart.
  const c=cfg||{};
  h+=`<div class="card" style="margin-top:12px">
    <div class="between"><div><h3>Bus &amp; polling</h3> <span class="tag warn">changes here need a restart</span></div>
      <button class="alt sm" data-act="panel" data-val="bus" aria-label="${panel==='bus'?'Close':'Change'} bus and polling settings">${panel==='bus'?'Close':'Change'}</button></div>
    <div class="hint">${c.serial?`${esc(c.serial.baud_rate)} ${esc(c.serial.data_bits)}${esc(String(c.serial.parity||'n')[0].toUpperCase())}${esc(c.serial.stop_bits)}, ${c.serial.override?'<b>overridden here</b>':'set by the driver'}`:'—'} · polling every ${esc((c.polling||{}).interval_seconds??10)} s. Only override the line when discovery found a device at a profile the driver does not lead with — otherwise the driver decides, and that is right for almost every install.</div>
    ${panel==='bus'?busForm(c):''}
  </div>`;
  // The refresh timer skips an identical repaint; an action's repaint always draws.
  if(!(timer&&drawn.inv===h))$('#inv').innerHTML=h;
  drawn.inv=h;
  tickInvAges();
  // Also on every paint, not only on change: a form just opened with an unset must-pick option
  // must not offer an enabled Save.
  gateForms();
  if(panel==='bus')wireBusForm();
  if(panel==='wiz'&&wizStep===4)wizLoadDrivers();
}

// What the open device panel currently SHOWS, as opposed to what is stored: without it a repaint
// after changing the driver would snap the select back and never show the new driver's options.
let devDraft=null;

/// What is STORED for a configuration row: slot 0 is `driver`, 1..N are additional_devices[0..].
///
/// One lookup for both kinds of card: a row that has not started has a slot even though it has
/// no device id, no identity and no entry in devCache. Everything the form needs comes from
/// the configuration, which is also the only thing Save writes.
function storedRow(slot){
  const d=slot===0?((cfg&&cfg.driver)||{}):((((cfg&&cfg.additional_devices)||[])[slot-1])||{});
  return {drv:(slot===0?d.id:d.driver_id)||'',label:d.label||'',options:d.options||{}};
}
/// The form for one configuration row, started or not.
///
/// It reads the CONFIGURATION, not the running device: after a driver change is saved,
/// `identity.driver_id` still names the old driver until the restart, so a form built from it
/// would write the old driver back over the pending change.
function deviceForm(slot){
  const primary=slot===0;
  const st=storedRow(slot);
  const storedDrvId=st.drv;
  if(!devDraft||devDraft.slot!==slot)devDraft={slot,drv:storedDrvId,label:st.label};
  const drvId=devDraft.drv;
  const list=(drivers&&drivers.drivers)||[];
  // Stored option values apply only while the selection IS the configured driver; otherwise
  // the declared defaults do, so one driver's options are never saved under another's id.
  const stored=drvId===storedDrvId?st.options:{};
  const drv=list.find(x=>x.id===drvId);
  let h=`<form class="hair" novalidate data-form="dev:${esc(slot)}">
    <span class="tag warn">changes here need a restart</span>
    <label for="dv_label">Name</label>
    <input id="dv_label" value="${esc(devDraft.label)}" placeholder="Shed" autocomplete="off"
      oninput="devDraft.label=this.value">
    <div class="hint">Shown here and in Home Assistant instead of the id. Renaming never changes the id, so history is kept.</div>
    <label for="dv_drv">Driver</label>
    <select id="dv_drv" onchange="devDraft.drv=this.value;paintInverters()">${list.map(x=>
      `<option value="${esc(x.id)}" ${x.id===drvId?'selected':''}>${esc(x.display_name)} (${esc(x.support_level)})${
        primary||canShare(x.id)?'':' — one inverter per bridge'}</option>`).join('')}</select>
    ${drvId!==storedDrvId?'<div class="hint" style="color:var(--warn)">A different driver from the one running. Its options below start at this driver\u2019s own defaults, not the stored ones.</div>':''}`;
  h+=optionFields(drv,stored,'dv_o_');
  h+=`<div class="acts">
      <button data-act="save-device" data-val="${slot}">Save</button>
      <button type="button" class="alt" onclick="togglePanel(null)">Cancel</button>
      <span style="flex:1"></span>
      ${primary?'':`<button type="button" class="dangerAlt" data-act="remove-extra" data-val="${slot-1}">Remove this inverter</button>`}
    </div>
    <div class="hint">${primary?'This is the first inverter, which every build has. Point it at a different driver rather than removing it.'
      :'Removing it does not remove what it already published: the old entities stay in Home Assistant, available, showing their last value.'}</div>
    <div id="dv_msg" class="msg hide"></div></form>`;
  return h;
}
/// A driver's declared options, at their stored-or-declared values. Rendered from the driver's
/// own declaration, so a new driver's options appear with no frontend change.
function optionFields(drv,stored,prefix){
  const opts=(drv&&drv.options)||[];
  return opts.map(o=>{
    const cur=(stored||{})[o.key]??o.default_value??'';
    const hint=o.description?`<div class="hint">${esc(o.description)}</div>`:'';
    if(o.allowed_values&&o.allowed_values.length){
      // An empty entry among the allowed values is the driver saying "unset means my default".
      // For a register map that silently means the DEFAULT map, so it is labelled and left
      // unselected until someone picks: probing identifies the protocol, never the model, and
      // the wrong map produces believable numbers.
      const hasBlank=o.allowed_values.includes('');
      const known=o.allowed_values.includes(cur);
      const needs=hasBlank&&cur==='';
      return `<label for="${prefix}${esc(o.key)}">${esc(o.display_name)}</label>
        <select id="${prefix}${esc(o.key)}" data-opt="${esc(o.key)}" ${hasBlank?'data-mustpick="1"':''} onchange="gateForms()">
        ${(known?'':`<option value="${esc(cur)}" selected>${esc(cur)} — not recognised</option>`)}
        ${o.allowed_values.map((v,i)=>`<option value="${esc(v)}" ${v===cur&&!needs?'selected':''}>${v===''?'— choose —':esc((o.allowed_labels&&o.allowed_labels[i])||v)}</option>`).join('')}
        </select>${hint}`;
    }
    const num=o.min_value!==undefined?` type="number" min="${esc(o.min_value)}" max="${esc(o.max_value)}"`:'';
    return `<label for="${prefix}${esc(o.key)}">${esc(o.display_name)}</label>
      <input id="${prefix}${esc(o.key)}"${num} data-opt="${esc(o.key)}" value="${esc(cur)}" autocomplete="off">${hint}`;
  }).join('');
}
/// Marks a Save as not ready while any option the driver marked ambiguous-when-empty is still
/// empty. aria-disabled, not disabled: a disabled button leaves the tab order, so a keyboard
/// user never reached it to learn why. Pressing it anyway is refused by the check above, which
/// says what to choose and moves the focus there. The wizard's Confirm sits outside its options.
function gateForms(){
  // The reason is shown in the panel's message and tied to the button only while it holds: a
  // description is read even from a hidden element. It takes the message over, even a save
  // result: once an option is back on "— choose —" that result no longer describes the form.
  const gate=(box,b,m)=>{if(!box||!b||!m)return;
    const f=[...box.querySelectorAll('[data-mustpick]')].find(e=>e.value==='');
    b.setAttribute('aria-disabled',String(!!f));
    if(f){m.className='msg warn';m.textContent=pickWhy(f);m.dataset.gate='1';delete m.dataset.for;
      b.setAttribute('aria-describedby',m.id)}
    else{b.removeAttribute('aria-describedby');if(m.dataset.gate){delete m.dataset.gate;m.classList.add('hide')}}};
  document.querySelectorAll('form[data-form]').forEach(f=>gate(f,[...f.querySelectorAll('button')].find(b=>b.textContent==='Save'),f.querySelector('.msg')));
  gate($('#wz_opts'),$('#wz_go'),$('#wz_note'));
}
// Which /devices entry is the one configured under `driver`, as opposed to additional_devices.
// Order is the boot order, and the primary is always first.
function isPrimary(id){return invIds[0]===id}
/// The configuration row a running device came from: 0 is the primary driver, 1..N are
/// additional_devices[0..N-1], and -1 when it cannot be placed.
///
/// The firmware plans the rows, starts them, and refuses some -- a driver that cannot share a
/// bus, or a row resolving to an id another row already took, which skips the LATER one. So the
/// running devices are not the configured rows minus a suffix, and counting or matching driver
/// ids would put a Remove button on a working inverter.
///
/// config_slot is that mapping, handed over by the only code that knows it. The fallback covers
/// a bridge on firmware from before that field existed, where only the first device can be
/// placed with any confidence.
function slotOf(id){
  const v=(devCache[id]||{}).config_slot;
  if(typeof v==='number'&&v>=0)return v;
  return isPrimary(id)?0:-1;
}
function readOpts(prefix){
  const out={};
  document.querySelectorAll('[id^="'+prefix+'"][data-opt]').forEach(e=>out[e.dataset.opt]=e.value);
  return out;
}

// ---------------- Integrations ----------------
function paintInt(){
  const c=cfg;
  if(!c){$('#int').innerHTML='<div class="dim">Reading the configuration…</div>';return}
  const b=(S&&S.bridge)||{}, fleet=(S&&S.devices)||[];
  const units=fleet.length?fleet:[{id:'—',label:''}];
  let h=`<div class="stack">
  <div class="card">
    <div class="between"><div style="display:flex;align-items:center;gap:8px">
      <span class="dot ${b.mqtt_connected?'ok':(c.mqtt.enabled?'bad':'off')}"></span><h3>MQTT &amp; Home Assistant</h3></div>
      <span class="hint" style="margin:0">${c.mqtt.enabled?(b.mqtt_connected?'connected':'enabled, not connected'):'off'}${
        c.mqtt.discovery_enabled?' · discovery on':''}</span></div>
    <div class="hint">Each inverter appears in Home Assistant as its own device, named by the name you gave it here.</div>
    <div class="cols" style="margin-top:16px">
      <div class="fact"><div class="k">Broker</div><div>${esc(c.mqtt.host||'—')}:${esc(c.mqtt.port)}</div></div>
      <div class="fact"><div class="k">Base topic</div><div><code>${esc(c.mqtt.base_topic)}</code></div></div>
      <div class="fact"><div class="k">Publishes refused</div><div>${esc(diag&&diag.mqtt_publish_failure_total!=null?diag.mqtt_publish_failure_total:'—')}</div></div>
    </div>
    <div class="acts"><button class="alt sm" data-act="panel" data-val="mqtt">${panel==='mqtt'?'Close':'Change MQTT settings'}</button></div>
    ${panel==='mqtt'?mqttForm(c):''}
  </div>
  <div class="card">
    <div class="between"><div style="display:flex;align-items:center;gap:8px">
      <span class="dot ${b.modbus_listening?'ok':(c.modbus.enabled?'bad':'off')}"></span><h3>Modbus TCP</h3></div>
      <span class="hint" style="margin:0">${!c.modbus.enabled?'off':b.modbus_listening?`listening on :${esc(c.modbus.port)} · ${esc(b.modbus_clients??0)} of ${esc(c.modbus.max_clients)} clients`:`enabled, not listening on :${esc(c.modbus.port)}`}</span></div>
    <div class="hint">One unit id per inverter, consecutively from ${esc(c.modbus.unit_id)} — the register map is the same at each. Writing is permanently disabled: no driver in this build can write to an inverter.</div>
    <table><tr><th scope="col" style="width:96px">Unit id</th><th scope="col">Inverter</th></tr>
      ${units.map((f,i)=>`<tr><th scope="row">${esc(Number(c.modbus.unit_id)+i)}</th><td>${esc(f.label||f.id)}</td></tr>`).join('')}
    </table>
    <div class="acts"><button class="alt sm" data-act="panel" data-val="modbus">${panel==='modbus'?'Close':'Change Modbus settings'}</button></div>
    ${panel==='modbus'?modbusForm(c):''}
  </div>
  <div class="card">
    <h3>Always on, nothing to configure</h3>
    <div class="hint">On this bridge's address, same port as this page. Reads need no password — the threat model is a trusted LAN. Everything that changes something does.</div>
    <table>
      <tr><th scope="row" class="dim">Prometheus</th><td><code>/metrics</code> <span class="dim">— one <code>device=</code> label per inverter</span></td></tr>
      <tr><th scope="row" class="dim">REST</th><td><code>/api/v1/status</code>, <code>/devices</code>, <code>/diagnostics</code>, <code>/config</code></td></tr>
      <tr><th scope="row" class="dim">Live updates</th><td><code>/api/v1/events</code> <span class="dim">(server-sent events, a stream the page keeps open)</span></td></tr>
    </table>
  </div></div>`;
  $('#int').innerHTML=h;
}
function mqttForm(c){
  return `<form class="hair" novalidate data-form="mqtt">
    <span class="tag warn">changes here need a restart</span>
    <label class="check"><input id="mq_en" type="checkbox" ${c.mqtt.enabled?'checked':''}> Publish over MQTT</label>
    <label class="check"><input id="mq_disc" type="checkbox" ${c.mqtt.discovery_enabled?'checked':''}> Home Assistant discovery — entities appear on their own</label>
    <label for="mq_host">Broker host</label><input id="mq_host" value="${esc(c.mqtt.host)}" autocomplete="off">
    <label for="mq_port">Port</label><input id="mq_port" class="sh" type="number" min="1" max="65535" value="${esc(c.mqtt.port)}">
    ${credField('mq_user','Username',c.mqtt.username_set)}
    ${pwField('mq_pw','Password',c.mqtt.password_set)}
    <div class="hint">Neither is ever sent back to this page. Blank means keep.</div>
    <label for="mq_topic">Base topic</label><input id="mq_topic" value="${esc(c.mqtt.base_topic)}" autocomplete="off">
    <div class="hint">Topics become <code>${esc(c.mqtt.base_topic)}/&lt;inverter id&gt;/&lt;measurement&gt;</code>. Changing it leaves the old topics behind in the broker.</div>
    <div class="acts"><button onclick="saveMqtt()">Save</button><button type="button" class="alt" onclick="togglePanel(null)">Cancel</button></div>
    <div id="mq_msg" class="msg hide"></div></form>`;
}
function modbusForm(c){
  return `<form class="hair" novalidate data-form="modbus">
    <span class="tag warn">changes here need a restart</span>
    <label class="check"><input id="mb_en" type="checkbox" ${c.modbus.enabled?'checked':''}> Serve Modbus TCP</label>
    <label for="mb_port">Port</label><input id="mb_port" class="sh" type="number" min="1" max="65535" value="${esc(c.modbus.port)}">
    <label for="mb_unit">First unit id</label><input id="mb_unit" class="sh" type="number" min="1" max="247" value="${esc(c.modbus.unit_id)}">
    <div class="hint">Each further inverter takes the next id up.</div>
    <label for="mb_max">Max clients at once</label><input id="mb_max" class="sh" type="number" min="1" max="8" value="${esc(c.modbus.max_clients)}">
    <label for="mb_idle">Idle timeout (seconds)</label><input id="mb_idle" class="sh" type="number" min="0" value="${esc(c.modbus.idle_timeout_seconds)}">
    <div class="hint">Eight at once is this firmware's ceiling. Past the limit a client still connects but is never answered, so raise it if Home Assistant, a scraper and a poller share this bridge. The idle timeout drops a silent client to free its slot; 0 never drops one.</div>
    <div class="acts"><button onclick="saveModbus()">Save</button><button type="button" class="alt" onclick="togglePanel(null)">Cancel</button></div>
    <div id="mb_msg" class="msg hide"></div></form>`;
}
// readonly-until-focus on every credential field: browsers autofill saved passwords at render
// time whatever autocomplete says, and an autofilled field is indistinguishable from a typed
// one at save -- so saving any other setting in the same panel would silently overwrite the
// stored password.
function pwField(id,label,isSet){
  return `<label for="${id}">${label}</label>
    <input id="${id}" type="password" placeholder="${isSet?'(unchanged)':'(not set)'}" autocomplete="new-password" readonly onfocus="this.removeAttribute('readonly')">`;
}
function credField(id,label,isSet){
  return `<label for="${id}">${label}</label>
    <input id="${id}" autocomplete="off" autocapitalize="none" autocorrect="off" spellcheck="false"
      placeholder="${isSet?'(unchanged)':'(not set)'}" readonly onfocus="this.removeAttribute('readonly')">`;
}

// ---------------- Health ----------------
let diag=null;
// One request in flight at a time: the first load fires it un-awaited, and the Health tab awaits
// it when stale, so landing on Health first must not send both.
let diagP=null;
function loadDiag(){
  return diagP||(diagP=getJson('/api/v1/diagnostics')
    .then(d=>{diag=d;diagAt=Date.now()},()=>{}).finally(()=>{diagP=null}));
}
// /diagnostics is not refetched on every refresh (once a second would double the requests to a
// board that is slow to answer). The bus counters move only with a poll, and /status already
// carries the poll totals: so refetch when they differ from the ones in the diagnostics we hold.
// Uptime, free memory and signal come fresh from /status (liveDiag below); the 30 s floor covers
// the rest (reconnect and request counters) and a bridge with nothing to poll.
let diagAt=0;
const pollsOf=o=>o?(o.poll_success_total||0)+(o.poll_failure_total||0):-1;
const diagStale=()=>!diag||pollsOf(S)!==pollsOf(diag)||Date.now()-diagAt>30000;
// What Health draws: the held diagnostics, overlaid with the fields /status carries fresh every
// second, so uptime, free memory and signal do not step every 30 s. The overlay keeps the
// low-water mark correct: a fresher "free now" below the held minimum IS the new minimum.
function liveDiag(){
  const d={...(diag||{})}, b=(S&&S.bridge)||{};
  for(const k of ['uptime_seconds','free_heap_bytes','wifi_rssi_dbm'])if(b[k]!=null)d[k]=b[k];
  if(S&&S.poll_success_total!=null){d.poll_success_total=S.poll_success_total;d.poll_failure_total=S.poll_failure_total}
  if(d.free_heap_bytes!=null&&d.minimum_free_heap_bytes!=null)
    d.minimum_free_heap_bytes=Math.min(d.minimum_free_heap_bytes,d.free_heap_bytes);
  return d;
}
// The names a person would ask for. The raw field stays on /api/v1/diagnostics untouched for
// anything scraping it -- this map is presentation, not a second source of truth.
const DIAGGROUPS=[
  ['The bus',[['poll_success_total','Polls that succeeded'],['poll_failure_total','Polls that failed'],
    ['consecutive_poll_failures','Failed in a row right now'],['checksum_error_total','Bad checksums'],
    ['rs485_timeout_total','Timeouts waiting for a reply'],['invalid_frame_total','Frames that made no sense']]],
  ['The network',[['wifi_rssi_dbm','WiFi signal','dBm'],['wifi_power_save','WiFi power save','ps'],['wifi_reconnect_total','WiFi reconnects'],
    ['mqtt_reconnect_total','MQTT reconnects'],['mqtt_publish_failure_total','MQTT publishes refused'],
    ['modbus_client_connections_total','Modbus clients since boot'],['rest_requests_total','API requests']]],
  ['Memory',[['free_heap_bytes','Free now','kB'],['minimum_free_heap_bytes','Lowest it has ever been','kB'],
    ['max_alloc_heap_bytes','Largest single block','kB'],['psram_free_bytes','PSRAM free','kB'],
    ['rs485_stack_free_bytes','RS485 task stack spare','kB'],['loop_stack_free_bytes','Main task stack spare','kB']]],
  ['This boot',[['uptime_seconds','Running for','up'],['reset_reason','Why it started','why'],
    ['ota_image_state','Firmware image'],['coredump_present','Crash dump stored'],
    ['board','Board'],['last_error','Last error']]],
];
function paintHealth(){
  const d=diag||{};
  // The four counters move on every poll. They are written by liveFields() into their own
  // nodes, so the tab around them -- the log and its scroll position, the level dropdown, the
  // pause box -- is never rebuilt to move a number.
  let h=`<div class="tiles">
    <div class="card"><div class="k">Polls succeeded</div><div class="v" id="h_polls"></div></div>
    <div class="card"><div class="k">Bus errors</div><div class="v" id="h_bus"></div></div>
    <div class="card"><div class="k">Memory free</div><div class="v" id="h_mem"></div></div>
    <div class="card"><div class="k">Last restart</div><div class="v" id="h_up"></div></div>
  </div>`;
  if(d.coredump_present){
    h+=`<div class="card bad" style="margin-top:12px"><h3>A crash dump is stored</h3>
      <div class="hint">Task <code>${esc(d.coredump_task||'—')}</code> at <code>${esc(d.coredump_pc||'—')}</code>${
        d.coredump_cause_name?' — '+esc(d.coredump_cause_name):''}. The backtrace is on
        <code>/api/v1/diagnostics</code>; attach it to an issue.</div></div>`;
  }
  h+=`<div class="card" style="margin-top:12px">
    <div class="between"><h3>Log</h3>
      <div style="display:flex;gap:8px;align-items:center;flex-wrap:wrap">
        <span class="hint" style="margin:0">show</span>
        ${[['all','everything'],['warn','warnings & errors'],['bus','RS485 only']].map(([k,n])=>
          `<button class="pill${logFilter===k?'':' off'}" data-act="log-filter" data-val="${k}">${esc(n)}</button>`).join('')}
        <span style="width:1px;height:18px;background:var(--line)"></span>
        <span class="hint" style="margin:0">level</span>
        <select id="loglevel" class="tiny" aria-label="Log level" onchange="setLogLevel(this.value)">${['error','warn','info','debug','trace'].map(l=>
          `<option ${cfg&&cfg.logging.level===l?'selected':''}>${l}</option>`).join('')}</select>
        <label class="check" style="margin:0;font-size:0.75rem;color:var(--dim)"><input type="checkbox" ${logPaused?'checked':''} onchange="logPaused=this.checked"> pause</label>
        <button class="alt pill" onclick="copyForIssue(this)">Copy for an issue</button>
      </div></div>
    <div class="hint">Level is here, next to the log, instead of on a settings page — it is the one setting you change while reading this. Filtering happens in this browser, so it costs the bridge nothing.</div>
    <div id="loginfo" class="hint"></div>
    <div id="logbox"></div>
  </div>
  <div class="card" style="margin-top:12px">
    <div class="between"><h3>Counters</h3><button class="alt pill" onclick="copyCounters(this)">Copy as text</button></div>
    <div class="hint">Named the way a person would ask for them; the raw field name is still on <code>/api/v1/diagnostics</code>, unchanged.</div>
    <div class="groups" id="h_counters" style="margin-top:16px"></div>
  </div>
  ${driverCaptureHtml()}
  ${regReadHtml()}`;
  $('#health').innerHTML=h;
  if(regRead)renderRegRead(regRead);
  // Rendered again after the card exists: this capture keeps its last report in a variable, so a
  // repaint of the tab does not throw away a recording somebody is still reading.
  if(driverCapture)renderDriverCapture(driverCapture);
  renderLogs();
}
let logLines=[], logMeta='', logStop=false, logBusy=false, logNote='';
async function loadLogs(force){
  // Never prompts by itself. The log is admin-gated, and opening a tab, least of all on a timer,
  // must not raise a password dialog nobody asked for. Signing in is a deliberate click.
  if(!sessionStorage.getItem('hg_auth')&&!force){
    const box=$('#logbox');
    if(box)box.innerHTML='<span class="dim">The log is admin-gated: raw lines carry protocol traffic and internal state. '+
      '<button type="button" class="link" onclick="loadLogs(true)">Sign in to read it</button></span>';
    return;
  }
  if(logStop||(logPaused&&!force))return;
  // One at a time. This runs on every refresh tick, and against a bridge that has stopped
  // answering each request waits out its timeout: without the guard they stack up and take the
  // browser's few connections to the host away from everything else.
  if(logBusy)return;
  logBusy=true;
  let r;
  try{r=await authFetch('/api/v1/logs?limit=64')}finally{logBusy=false}
  // A 401 latches as well as a cancel: this runs on a timer, and without the latch the dialog
  // reappears every few seconds and cannot be escaped except by leaving the tab.
  if(r.cancelled||r.status===401){
    logStop=true;
    $('#logbox').innerHTML='<span class="dim">'+
      (r.cancelled?'Sign-in cancelled.':'Sign-in was not accepted — check the username as well as the password.')+
      ' <button type="button" class="link" onclick="logStop=false;loadLogs(true)">Try again</button></span>';
    return;
  }
  if(!r.ok){const li=$('#loginfo');if(li)li.textContent=httpWhy(r);return}
  const d=await r.json();
  logLines=d.lines||[];
  logMeta=`level ${d.level} — ${d.total} lines since boot, showing last ${d.returned}`;
  renderLogs();
}
/// The Counters card's contents. Its own function because liveFields() rewrites it on every
/// poll: "Failed in a row right now" exists to be watched live while somebody wiggles a wire.
/// Rebuilding the whole tab to move the readings would take the log, and the reader's place in
/// it, with it.
function countersHtml(){
  const d=liveDiag();
  return DIAGGROUPS.map(([title,rows])=>
    `<div><h4 class="k" style="margin-bottom:6px">${esc(title)}</h4>${rows.map(([key,label,unit])=>{
      let v=d[key];
      if(v===undefined)return '';
      if(v===null)v='—';
      else if(unit==='kB')v=kb(v);
      else if(unit==='up')v=up(v);
      else if(unit==='why')v=why(v,d);
      else if(unit==='ps')v=v==='none'?'off':'on ('+String(v).replace('_',' ')+')';
      else if(unit)v=v+' '+unit;
      else if(typeof v==='boolean')v=v?'yes':'no';
      else if(typeof v==='number')v=sp(v);
      else if(v==='')v='none since boot';
      return `<div class="row rule"><span style="color:var(--mid)">${esc(label)}</span><span>${esc(v)}</span></div>`;
    }).join('')}</div>`).join('');
}
function renderLogs(){
  const box=$('#logbox');if(!box)return;
  const li=$('#loginfo');
  if(li)li.textContent=logMeta+(logNote?' · '+logNote:'');
  const keep=l=>logFilter==='all'?true:logFilter==='warn'?(l.includes('[W]')||l.includes('[E]'))
    :/rs485|modbus|poll|crc|checksum|timeout/i.test(l);
  const atBottom=box.scrollHeight-box.scrollTop-box.clientHeight<40;
  const lines=logLines.filter(keep);
  box.innerHTML=lines.map(l=>{
    const cls=l.includes('[E]')?'le':l.includes('[W]')?'lw':'';
    return cls?`<span class="${cls}">${esc(l)}</span>`:esc(l);
  }).join('\n')||'<span class="dim">Nothing matches this filter.</span>';
  if(atBottom)box.scrollTop=box.scrollHeight;
}
async function setLogLevel(level){
  const r=await patch({logging:{level}});
  if(r.ok){logNote='';if(cfg)cfg.logging.level=level;loadLogs(true);announce('Log level set to '+level+'.');return}
  // Refused or unreachable: the select already shows the new level, the bridge still runs the old
  // one. Put the select back and say why, or the log silently never gets verbose. Kept in logNote
  // so the next log refresh, a second later, does not wipe the reason off the line it shares.
  const sel=$('#loglevel');
  if(sel&&cfg)sel.value=cfg.logging.level;
  logNote='log level not changed: '+r.why;
  const li=$('#loginfo');
  if(li)li.textContent=logMeta+' · '+logNote;
  announce(logNote,true);
}
// Confirms in the button itself. Silent success is indistinguishable from a broken button.
//
// navigator.clipboard does not exist outside a secure context, and the only non-HTTPS origin
// browsers count as one is localhost -- never a LAN address. Every bridge is reached by IP over
// plain HTTP, so the selection fallback is the path that actually runs.
//
// There is no isSecureContext test here: the API is [SecureContext], so the property existing
// IS the secure-context test. Measured on Chrome and on Firefox at http://<lan-ip>/, where both
// report `typeof navigator.clipboard === 'undefined'`.
function copyText(text,btn){
  const done=ok=>{
    if(!btn)return;
    // The idle label is captured ONCE, in a data attribute: read on every call, a second click
    // inside the two seconds would capture 'Copied' as the label to restore.
    if(!btn.dataset.idle)btn.dataset.idle=btn.textContent;
    btn.textContent=ok?'Copied':'Could not copy — select it by hand';
    announce(btn.textContent,!ok);
    setTimeout(()=>{btn.textContent=btn.dataset.idle},2000);
  };
  if(navigator.clipboard){
    // The try is for something that assigned the property anyway -- a polyfill, an extension,
    // a webview shim. Such a thing can throw, or return a value with no .then, and both throw
    // synchronously here; uncaught, the click would end with the button saying nothing. An
    // async rejection is handled below, as a real refusal is.
    try{
      navigator.clipboard.writeText(text).then(()=>done(true),()=>done(copyBySelection(text)));
      return;
    }catch(e){ /* fall through to the selection copy */ }
  }
  done(copyBySelection(text));
}
// execCommand('copy') is deprecated and is still the only thing that works here. It copies the
// document's selection, so the text has to exist in the DOM and be selected: hence the
// off-screen textarea. readonly keeps a mobile keyboard from appearing, and setSelectionRange
// is what iOS Safari honours when select() alone does nothing.
function copyBySelection(text){
  // Everything inside the try, and the cleanup in a finally. Selecting text moves the focus and
  // puts a node in the document: a throw in between must not leave an invisible readonly
  // textarea in the tab order, or the caret in it.
  let ta=null;
  const had=document.activeElement;
  try{
    ta=document.createElement('textarea');
    ta.value=text;
    ta.setAttribute('readonly','');
    ta.style.position='fixed';
    ta.style.top='-1000px';
    document.body.appendChild(ta);
    ta.select();
    ta.setSelectionRange(0,text.length);
    return document.execCommand('copy');
  }catch(e){
    return false;
  }finally{
    if(ta)ta.remove();
    if(had)had.focus();
  }
}
function copyForIssue(btn){
  const b=(S&&S.bridge)||{};
  copyText(`Heliograph ${b.firmware_version} on ${b.board_id||'?'}\n`+
    `${(S&&S.devices||[]).map(f=>`${f.id}: online=${f.online} valid=${f.data_valid} stale=${f.data_stale} last=${f.last_successful_poll_seconds_ago}`).join('\n')}\n\n`+
    logLines.join('\n'),btn);
}
function copyCounters(btn){
  copyText(Object.entries(diag||{}).map(([k,v])=>k+': '+v).join('\n'),btn);
}

// ---------------- Bridge ----------------
function paintBridge(){
  const c=cfg;
  if(!c){$('#bridge').innerHTML='<div class="dim">Reading the configuration…</div>';return}
  const b=(S&&S.bridge)||{};
  let h='';
  if(pending.length){
    h+=`<div class="card warn">
      <h3>${esc(pending.length)} saved change${pending.length===1?'':'s'} waiting for a restart</h3>
      <div class="hint">${esc(pending.join(', '))}. The bridge keeps running on the old values until you restart — nothing is lost by waiting.</div>
      <div class="acts"><button style="background:var(--warn);color:var(--bg)" onclick="reboot('#br_msg')">Restart now</button></div>
      <div id="br_msg" class="msg hide"></div></div>`;
  }
  h+=`<div class="stack" style="margin-top:${pending.length?'12px':'0'}">
  <div class="card">
    <div class="between"><h3>Network</h3>
      <button class="alt sm" data-act="panel" data-val="net" aria-label="${panel==='net'?'Close':'Change'} network settings">${panel==='net'?'Close':'Change'}</button></div>
    <div class="cols" style="margin-top:12px">
      <div class="fact"><div class="k">WiFi</div><div>${esc(c.wifi.ssid||'—')}<span id="bridge_wifi"></span></div></div>
      <div class="fact"><div class="k">Address</div><div>${c.wifi.ip?esc(c.wifi.ip)+' (static)':'automatic (DHCP)'}</div></div>
      <div class="fact"><div class="k">Clock</div><div id="bridge_clock"></div></div>
    </div>
    ${panel==='net'?netForm(c):''}
  </div>
  <div class="card">
    <div class="between"><h3>Access &amp; safety</h3>
      <button class="alt sm" data-act="panel" data-val="access" aria-label="${panel==='access'?'Close':'Change'} access and safety settings">${panel==='access'?'Close':'Change'}</button></div>
    <div class="note ${c.security.read_only_mode!==false?'ok':''}" style="${c.security.read_only_mode===false?'border-color:var(--warn)':''}">
      <span class="dot ${c.security.read_only_mode!==false?'ok':'warn'}"></span>
      <span>${c.security.read_only_mode!==false
        ?'<b>Monitoring only.</b> Control is not allowed: every inverter command is refused and no relay moves. This is the default; turn on <i>Allow control</i> only when you mean to steer an inverter or curtail it with the DRM relays (demand response modes).'
        :`<b>Control is allowed.</b> Relays and setpoints still have their own switch: relays ${(c.relays||{}).enabled?'enabled':'off'}, inverter writes ${(c.control||{}).inverter_writes_enabled?'enabled':'off'}.`}</span>
    </div>
    ${(b.relays||[]).length?`<div class="hint">This board has ${esc(b.relays.length)} relay${b.relays.length===1?'':'s'}. ${
      (c.relays||{}).enabled?'Relays are enabled.':'Relays are switched off.'}${
      (c.relays||{}).enabled&&c.security.read_only_mode!==false?' <b style="color:var(--warn)">Both gates must be open before a contact can move — no relay will move until control is allowed.</b>':''}</div>`
      :'<div class="hint">This board has no relays.</div>'}
    ${panel==='access'?accessForm(c,b):''}
  </div>
  <div class="card">
    <h3>Backup</h3>
    <div class="hint">One file with every setting. Keep it somewhere other than this bridge — it turns a dead board into a twenty-minute job. A restore shows exactly what would change before anything happens, and the configuration from just before it is kept when the flash has room for it, so a wrong file is undoable.</div>
    <label class="check"><input id="bk_sec" type="checkbox"> Include passwords (WiFi, MQTT, admin)</label>
    <div class="hint"><b>Off by default, and think before turning it on.</b> With it on the file holds those passwords in plain text, and it will sit in your downloads folder, sync to whatever cloud drive is watching it, and be the obvious thing to attach to a bug report. Without them a restore onto the same bridge still works — an absent password means keep the one it already has. Even so the file names your WiFi network, the broker and both usernames: treat it as private either way.</div>
    <div class="acts">
      <button class="alt sm" onclick="downloadBackup()">Download backup</button>
      <button class="alt sm" data-act="panel" data-val="restore">${panel==='restore'?'Close':'Restore from a file'}</button>
      <button class="alt sm" style="color:var(--dim)" onclick="undoRestore()">Undo the last restore</button>
    </div>
    <div id="bk_msg" class="msg hide"></div>
    ${panel==='restore'?`<div class="hair">
      <label for="rs_file">Backup file (.json)</label>
      <input id="rs_file" type="file" accept=".json,application/json">
      <div class="acts"><button onclick="previewRestore()">Show what would change</button></div>
      <div id="rs_msg" class="msg hide"></div><div id="rs_pv"></div></div>`:''}
  </div>
  <div class="card" id="updcard">
    <h3>Firmware</h3>
    <div id="updbox"><div class="hint">Checking…</div></div>
    <label class="check"><input id="upd_en" type="checkbox" ${(c.updates?c.updates.check_enabled!==false:true)?'checked':''} onchange="saveUpdateCheck(this.checked)"> Check for new releases automatically</label>
    <div id="upd_toggle_msg" class="hint"></div>
    <div class="hint">The check runs in <b>this browser</b>: it fetches one small file from the project's GitHub Pages site and compares it with the version this bridge reports. The bridge never opens a connection to the internet for it.</div>
    <div class="acts">
      <button class="alt sm" onclick="manualCheck()">Check now</button>
      <button class="alt sm" data-act="panel" data-val="ota">${panel==='ota'?'Close':'Install a .bin by hand'}</button>
      <button class="alt sm" onclick="reboot('#fw_msg')">Restart bridge</button>
    </div>
    <div id="fw_msg" class="msg hide"></div>
    ${panel==='ota'?`<div class="hair">
      <label for="ota_file">Firmware image (.bin)</label>
      <input id="ota_file" type="file" accept=".bin">
      <div class="hint">Use the image for <b>this board</b>: <code>heliograph-…-${esc((S&&S.bridge&&S.bridge.board_id)||'board')}.bin</code>, not the <code>-factory.bin</code> (that one is for the USB flasher). Keep this tab open and the bridge powered until it says installed.</div>
      <div class="acts"><button id="ota_btn" onclick="otaUpload()">Upload and install</button></div>
      <div id="ota_prog" class="prog" role="progressbar" aria-label="Firmware upload" aria-valuemin="0" aria-valuemax="100" aria-valuenow="0"><div></div></div>
      <div id="ota_msg" class="msg hide"></div>
      <div class="hint">The image is verified before the boot partition switches; a rejected upload leaves the running firmware untouched.</div></div>`:''}
  </div>
  <div class="card bad">
    <h3>Factory reset</h3>
    <div class="hint">Erases everything, including WiFi and passwords, and restarts into the setup portal. Download a backup first — with passwords, since a reset board has none to keep. The board's physical RESET button only reboots; holding <b>BOOT</b> for five seconds does what this does, and is the way back when you cannot reach this page.</div>
    <div class="acts"><button class="danger sm" onclick="factoryReset()">Erase and restart</button></div>
    <div id="fr_msg" class="msg hide"></div>
  </div></div>`;
  $('#bridge').innerHTML=h;
  liveFields();  // the card was just rebuilt; put the moving readouts back straight away
  if(panel==='net')wireNetForm();
  updRender();
}
function netForm(c){
  const isStatic=!!c.wifi.ip;
  return `<form class="hair" novalidate data-form="net">
    <span class="tag warn">changes here need a restart</span>
    <label for="nw_ssid">WiFi network</label>
    <div style="display:flex;gap:8px;flex-wrap:wrap;align-items:center;max-width:420px">
      <input id="nw_ssid" value="${esc(c.wifi.ssid||'')}" autocomplete="off" style="flex:1 1 220px">
      <button type="button" class="alt sm" id="nw_scanbtn" onclick="scanNetworks()">Scan</button>
    </div>
    <span id="nw_scanmsg" class="hint"></span>
    <select id="nw_pick" class="hide" aria-label="Networks found" onchange="if(this.value)document.querySelector('#nw_ssid').value=this.value"></select>
    ${pwField('nw_pw','WiFi password',c.wifi.password_set)}
    <div class="hint">Leave blank to keep. The stored value is never sent to this page.</div>
    <label for="nw_host">Hostname</label>
    <input id="nw_host" value="${esc(c.wifi.hostname||'')}" autocomplete="off">
    <div class="hint">This bridge is <code>http://${esc(c.wifi.hostname||'')}.local</code>. Letters, digits and hyphens only.</div>
    <label for="nw_name">Display name</label>
    <input id="nw_name" value="${esc(c.bridge_name||'')}" autocomplete="off">
    <div class="hint">Shown in Home Assistant and on this page. Spaces are fine, and it applies immediately.</div>
    <label for="nw_mode">How this bridge gets its address</label>
    <select id="nw_mode" onchange="wireNetForm()">
      <option value="dhcp" ${isStatic?'':'selected'}>Automatic (DHCP)</option>
      <option value="static" ${isStatic?'selected':''}>Static</option>
    </select>
    <div id="nw_static" class="${isStatic?'':'hide'}">
      <label for="nw_ip">IP address</label><input id="nw_ip" value="${esc(c.wifi.ip||'')}" autocomplete="off">
      <label for="nw_gw">Gateway</label><input id="nw_gw" value="${esc(c.wifi.gateway||'')}" autocomplete="off">
      <label for="nw_sn">Subnet mask</label><input id="nw_sn" value="${esc(c.wifi.subnet||'')}" autocomplete="off">
      <label for="nw_dns1">DNS server</label><input id="nw_dns1" value="${esc(c.wifi.dns1||'')}" autocomplete="off">
      <div class="hint">Required as soon as anything here is configured by name — an NTP server, an MQTT broker. Without it the clock never syncs and nothing says so.</div>
      <label for="nw_dns2">Second DNS server (optional)</label><input id="nw_dns2" value="${esc(c.wifi.dns2||'')}" autocomplete="off">
      <div class="hint"><b>Get this wrong and the bridge disappears.</b> A wrong address does not stop it joining the WiFi — it joins, and is then simply unreachable. If it goes missing, the way back without a USB cable is holding BOOT for five seconds, which erases every setting. Before you switch, download a backup from the Backup card below with <i>Include passwords</i> ticked.</div>
    </div>
    <label class="check"><input id="nw_ntp" type="checkbox" ${c.ntp.enabled?'checked':''}> Set the clock over NTP</label>
    <label class="check"><input id="nw_ntpdhcp" type="checkbox" ${c.ntp.use_dhcp?'checked':''}> Use the NTP server offered by DHCP</label>
    <label for="nw_ntps">NTP server (fallback)</label><input id="nw_ntps" value="${esc(c.ntp.server||'')}" autocomplete="off">
    <label for="nw_tz">Timezone</label>
    <select id="nw_tz" onchange="wireNetForm()">${tzOptions(c.ntp)}</select>
    <span id="nw_tzc" class="${tzKnown(c.ntp)?'hide':''}">
      <label for="nw_tzcustom">POSIX TZ string</label>
      <input id="nw_tzcustom" value="${esc(c.ntp.timezone||'')}" autocomplete="off">
      <div class="hint">For zones not in the list, e.g. <code>CET-1CEST,M3.5.0,M10.5.0/3</code>.</div>
    </span>
    <div class="acts"><button onclick="saveNetwork()">Save</button><button type="button" class="alt" onclick="togglePanel(null)">Cancel</button></div>
    <div id="nw_msg" class="msg hide"></div></form>`;
}
// Hidden rather than disabled on DHCP: an empty field still on screen reads as "you may fill
// this in", and on DHCP filling it in is exactly what the firmware refuses.
function wireNetForm(){
  const st=$('#nw_mode')&&$('#nw_mode').value==='static';
  if($('#nw_static')){
    $('#nw_static').classList.toggle('hide',!st);
    if(st&&!$('#nw_sn').value)$('#nw_sn').value='255.255.255.0';
  }
  if($('#nw_tzc'))$('#nw_tzc').classList.toggle('hide',$('#nw_tz').value!=='__custom');
}
// What each DRM role asks of the inverter, per AS/NZS 4777.2, so the dropdown says what the one
// role that switches an inverter off does. What a given inverter does with a line is in its own
// manual; this is what the standard asks for.
const DRM_ROLES={none:'not used',drm0:'disconnect: inverter off',drm1:'do not consume',
  drm2:'consume at most 50%',drm3:'consume at most 75%, source reactive power',drm4:'increase consumption',
  drm5:'do not generate',drm6:'generate at most 50%',drm7:'generate at most 75%, sink reactive power',
  drm8:'increase generation'};
const roleLabel=r=>(r==='none'?'None':r.toUpperCase())+' — '+(DRM_ROLES[r]||'unknown role');

// The confirmation a Save asks for, or '' when it needs none. Only what OPENS is asked about,
// and only what opens in effect: a path is open when Allow control AND its own switch are on,
// so ticking either half alone moves nothing and asks nothing -- the prompt comes with the
// second half. Turning anything off is never asked: it is always safe, and a prompt in the way
// of it is one prompt too many. A role change is asked about only while the relays are open,
// because only then can it move a contact; with either gate shut it changes a name.
function controlConfirmText(was,now){
  const wOpen=now.ctl&&now.iw, rOpen=now.ctl&&now.rl;
  const opens=[];
  if(wOpen&&!(was.ctl&&was.iw))opens.push('Inverter writes open: Home Assistant, MQTT and the API can send setpoints, such as a power limit, to an inverter.');
  const rOpens=rOpen&&!(was.ctl&&was.rl);
  if(rOpens)opens.push('Relays open: Home Assistant, MQTT and the API can move the contacts.');
  const changed=rOpen&&now.roles.some((r,i)=>r!=='none'&&r!==(was.roles[i]||'none'));
  if(!opens.length&&!changed)return '';
  let t=opens.join('\n');
  const roles=rOpens||changed?now.roles.map((r,i)=>r==='none'?'':`Relay ${i+1}: ${roleLabel(r)}`).filter(Boolean):[];
  if(roles.length)t+=(t?'\n\n':'')+'The relays then act as:\n'+roles.join('\n')+
    '\n\nA dead bridge must leave the inverter running: check that each line is on the terminal (NO or NC) that does that.';
  return t+'\n\nSave?';
}
// The control state a config describes, in the shape controlConfirmText compares.
function controlState(c){
  return {ctl:(c.security||{}).read_only_mode===false,iw:!!(c.control||{}).inverter_writes_enabled,
    rl:!!(c.relays||{}).enabled,roles:(c.relays||{}).roles||[]};
}
function accessForm(c,b){
  return `<form class="hair" novalidate data-form="access">
    <span class="tag">applied immediately</span>
    ${credField('ac_user','Admin username',true)}
    ${pwField('ac_pw','Admin password',c.security.password_set)}
    <div class="hint">Neither half is ever sent back to this page. <b>Write down anything other than “admin”: a forgotten username needs a factory reset.</b></div>
    <label for="ac_pw2">Admin password (again)</label>
    <input id="ac_pw2" type="password" data-same="ac_pw" autocomplete="new-password" readonly onfocus="this.removeAttribute('readonly')">
    <div class="hint">Only when you change it; leave both empty to keep the current one. A typo would lock you out until a factory reset, as in the setup portal.</div>
    <label class="check"><input id="ac_ctl" type="checkbox" ${c.security.read_only_mode===false?'checked':''}> Allow control</label>
    <div class="hint">Off by default: the bridge only monitors. This is the outermost gate on everything it can change (stored as <code>security.read_only_mode</code>, inverted). The relays and inverter writes each have their own switch below. Changing an inverter’s bus address needs only this one.</div>
    <label class="check"><input id="ac_iw" type="checkbox" ${(c.control||{}).inverter_writes_enabled?'checked':''}> Inverter writes enabled</label>
    <div class="hint">Lets Home Assistant, MQTT and the REST API send setpoints (such as a power limit) to an inverter. <i>Allow control</i> must also be on. A control appears only where the device has one confirmed on real hardware, or where its device settings allow unverified writes.</div>
    ${(b.relays||[]).length?`<label class="check"><input id="ac_rl" type="checkbox" ${(c.relays||{}).enabled?'checked':''}> Relays enabled</label>
      <div class="hint">Both this and <i>Allow control</i> are required before a contact can move. Disabling releases every relay. <b>A dead bridge must leave the inverter running:</b> put a line that asserts when closed on <b>NO</b>, and one that asserts when open on <b>NC</b> — the inverter's manual says which. Signal contacts only, never mains.</div>
      ${b.relays.map((_,i)=>`<label for="ac_r${i}">Relay ${i+1} role</label>
        <select id="ac_r${i}" data-role="${i}" class="sh">${Object.keys(DRM_ROLES).map(r=>
          `<option value="${r}" ${r===(((c.relays||{}).roles||[])[i]||'none')?'selected':''}>${esc(roleLabel(r))}</option>`).join('')}</select>`).join('')}`:''}
    <div class="acts"><button onclick="saveAccess()">Save</button><button type="button" class="alt" onclick="togglePanel(null)">Cancel</button></div>
    <div id="ac_msg" class="msg hide"></div></form>`;
}
function busForm(c){
  return `<form class="hair" novalidate data-form="bus">
    <span class="tag warn">changes here need a restart</span>
    <label for="bs_int">Poll interval (seconds)</label>
    <input id="bs_int" class="sh" type="number" min="2" max="600" value="${esc((c.polling||{}).interval_seconds??10)}">
    <div class="hint">With ${esc(invIds.length||1)} inverter${invIds.length===1?'':'s'} on one bus each is read every ${esc(((c.polling||{}).interval_seconds??10)*(invIds.length||1))} s. Faster than 5 s buys little: most inverters refresh their own registers about once a second.</div>
    <label class="check"><input id="bs_ovr" type="checkbox" ${c.serial.override?'checked':''} onchange="wireBusForm()"> Override the line settings the driver chooses</label>
    <div class="hint">Off, the driver configures the line itself — right for almost every install. The discovery wizard turns this on by itself when it finds a device at a profile the driver does not lead with, because the driver would otherwise go back to its own default on the next boot and the bus would fall silent.</div>
    <div class="cols" style="margin-top:12px;max-width:620px">
      <div><label for="bs_baud">Baud rate</label><input id="bs_baud" type="number" value="${esc(c.serial.baud_rate)}"></div>
      <div><label for="bs_par">Parity</label><select id="bs_par">${['none','even','odd'].map(x=>
        `<option ${c.serial.parity===x?'selected':''}>${x}</option>`).join('')}</select></div>
      <div><label for="bs_db">Data bits</label><input id="bs_db" type="number" value="${esc(c.serial.data_bits)}"></div>
      <div><label for="bs_sb">Stop bits</label><input id="bs_sb" type="number" value="${esc(c.serial.stop_bits)}"></div>
    </div>
    <div class="acts"><button onclick="saveBus()">Save</button><button type="button" class="alt" onclick="togglePanel(null)">Cancel</button></div>
    <div id="bs_msg" class="msg hide"></div></form>`;
}
function wireBusForm(){
  const on=$('#bs_ovr')&&$('#bs_ovr').checked;
  ['bs_baud','bs_par','bs_db','bs_sb'].forEach(id=>{if($('#'+id))$('#'+id).disabled=!on});
}
async function scanNetworks(){
  const btn=$('#nw_scanbtn'),msg=$('#nw_scanmsg'),pick=$('#nw_pick');
  btn.disabled=true;msg.textContent='scanning… (takes a few seconds)';
  try{
    const r=await authFetch('/api/v1/wifi/scan');
    const d=await r.json();
    if(!r.ok)throw new Error(httpWhy(r));
    const nets=d.networks||[];
    // A real <select>, not a datalist: a datalist filters on the field's current value, and
    // this field is prefilled with the active SSID, so the list would look empty for every other
    // network. The text field stays authoritative, so hidden SSIDs remain typable.
    pick.innerHTML='<option value="">— pick a network —</option>'+nets.map(n=>
      `<option value="${esc(n.ssid)}">${esc(n.ssid)}  (${esc(n.rssi)} dBm)${n.open?' — open':''}</option>`).join('');
    pick.classList.toggle('hide',!nets.length);
    msg.textContent=nets.length+' networks found.';
  }catch(e){msg.textContent='Scan failed: '+e.message}
  btn.disabled=false;
}

// ---------------- config writes ----------------
// Every panel PATCHes only its own section, so a panel left open for hours cannot write a stale
// copy of everything over changes made in another tab or by the wizard.
let pending=[];   // human labels of saved settings still waiting for a restart
const RESTART_NEEDED={
  'wifi.ssid':'WiFi network','wifi.password':'WiFi password','wifi.hostname':'Hostname',
  'wifi.ip':'IP address','wifi.gateway':'Gateway','wifi.subnet':'Subnet mask',
  'wifi.dns1':'DNS server','wifi.dns2':'Second DNS server',
  'mqtt.enabled':'MQTT on/off','mqtt.host':'MQTT broker','mqtt.port':'MQTT port',
  'mqtt.username':'MQTT username','mqtt.password':'MQTT password',
  'mqtt.base_topic':'MQTT base topic','mqtt.discovery_enabled':'Home Assistant discovery',
  'modbus.enabled':'Modbus on/off','modbus.port':'Modbus port','modbus.unit_id':'Modbus unit id',
  'modbus.max_clients':'Modbus max clients','modbus.idle_timeout_seconds':'Modbus idle timeout',
  'polling.interval_seconds':'Poll interval',
  'driver.id':'Active driver','driver.label':'First inverter name','driver.options':'Driver options',
  'ntp.enabled':'NTP on/off','ntp.use_dhcp':'NTP via DHCP','ntp.server':'NTP server','ntp.timezone':'Timezone',
  'serial.override':'RS485 line override','serial.baud_rate':'RS485 baud rate',
  'serial.parity':'RS485 parity','serial.data_bits':'RS485 data bits','serial.stop_bits':'RS485 stop bits',
  'additional_devices':'Extra inverters',
};
const pick_=(o,path)=>path.split('.').reduce((x,k)=>x&&x[k],o);
async function patch(body){
  const r=await authFetch('/api/v1/config',{method:'PATCH',
    headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});
  const d=await r.json().catch(()=>({}));
  if(r.ok){
    // Renaming the admin account invalidates the credential we just authenticated with, so the
    // very next admin action would 401. Re-key on the new name with the password half that just
    // worked.
    if(body.security&&body.security.admin_username){
      const cur=atob(sessionStorage.getItem('hg_auth')||'');
      if(cur){
        // Only the new NAME is encoded here. What atob returns is already the UTF-8 bytes that
        // were stored, one per character, so running the password half back through
        // TextEncoder would encode it a second time: 'ë' (c3 ab) would become c3 83 c2 ab and
        // break the credential. Invisible on ASCII passwords.
        const pw=cur.slice(cur.indexOf(':')+1);
        sessionStorage.setItem('hg_auth',btoa(String.fromCharCode(
          ...new TextEncoder().encode(body.security.admin_username+':'))+pw));
        sessionStorage.setItem('hg_user',body.security.admin_username);
      }
    }
    // The server is authoritative on whether a restart is needed; the map above only supplies
    // the labels.
    if(d.reboot_required){
      for(const [path,label] of Object.entries(RESTART_NEEDED)){
        const now=pick_(body,path);
        if(now===undefined)continue;
        if(path.endsWith('password')){if(now&&!pending.includes(label))pending.push(label);continue}
        if(JSON.stringify(now)!==JSON.stringify(pick_(cfg,path))&&!pending.includes(label))pending.push(label);
      }
    }
    // A 200 does not promise the document: when the bridge cannot render the saved config it
    // answers with the flag alone (older firmware, with nothing), and taking that as cfg would
    // leave every settings tab reading sections off an object that has none. Ask for it
    // instead, which helps when the refusal was a failed allocation; a document that has outgrown
    // its bound is refused again. Then the old one stays, stale until a reload but whole.
    const full=d.config||d;
    if(full.driver)cfg=full;
    else try{cfg=await getJson('/api/v1/config')}catch(e){}
    const el=$('#pending');
    el.textContent=pending.length+' change'+(pending.length===1?'':'s')+' waiting for a restart';
    el.classList.toggle('hide',!pending.length);
  }
  return {ok:r.ok,status:r.status,cancelled:r.cancelled,body:d,
    why:(d.error&&d.error.message)||httpWhy(r)};
}
/// Puts text in a live region so a screen reader says it. Emptied first, so the same message twice
/// ("Saved." after a second save) is still spoken the second time.
function announce(text,urgent){const r=$(urgent?'#sra':'#srs');r.textContent='';setTimeout(()=>{r.textContent=text},30)}
/// In-flight messages (cls '') are not announced: the upload and the recordings rewrite them on
/// every progress event, which would talk over everything. Their result is announced.
/// The banner is rewritten on every repaint and shared by two messages, so it is announced when
/// its TEXT changes -- not when it unhides, which misses one message replacing the other.
function showBanner(el,urgent){if(el.dataset.said!==el.textContent){el.dataset.said=el.textContent;announce(el.textContent,urgent)}
  el.classList.remove('hide')}
function say(sel,cls,text){const m=$(sel);if(!m)return;m.className='msg '+cls;m.innerHTML=text;m.classList.remove('hide');
  delete m.dataset.for;delete m.dataset.gate;
  if(cls)announce(m.textContent,cls==='err')}
const val=id=>{const e=$('#'+id);return e?e.value:''};
const num=id=>Number(val(id));
const chk=id=>{const e=$('#'+id);return e?e.checked:false};

async function saveMqtt(){
  const body={mqtt:{enabled:chk('mq_en'),discovery_enabled:chk('mq_disc'),host:val('mq_host'),
    port:num('mq_port'),base_topic:val('mq_topic')}};
  // Credentials travel only when typed: a blank field means keep, and GET never returns them.
  if(val('mq_user'))body.mqtt.username=val('mq_user').trim();
  if(val('mq_pw'))body.mqtt.password=val('mq_pw');
  const r=await patch(body);
  if(!r.ok){say('#mq_msg','err',esc(r.why));return}
  paintInt();
  say('#mq_msg','ok','Saved.'+(r.body.reboot_required?' Takes effect after a restart.':''));
}
async function saveModbus(){
  const r=await patch({modbus:{enabled:chk('mb_en'),port:num('mb_port'),unit_id:num('mb_unit'),
    max_clients:num('mb_max'),idle_timeout_seconds:num('mb_idle')}});
  if(!r.ok){say('#mb_msg','err',esc(r.why));return}
  paintInt();
  say('#mb_msg','ok','Saved. Takes effect after a restart.');
}
async function saveBus(){
  const r=await patch({polling:{interval_seconds:num('bs_int')},
    serial:{override:chk('bs_ovr'),baud_rate:num('bs_baud'),parity:val('bs_par'),
            data_bits:num('bs_db'),stop_bits:num('bs_sb')}});
  if(!r.ok){say('#bs_msg','err',esc(r.why));return}
  say('#bs_msg','ok','Saved. Takes effect after a restart.');
}
async function saveNetwork(){
  const st=val('nw_mode')==='static';
  const body={bridge_name:val('nw_name'),
    // On DHCP every address field is sent EMPTY, not omitted: clearing is how a bridge goes
    // back from static, and an omitted key means "leave alone" to the patch handler.
    wifi:{ssid:val('nw_ssid'),hostname:val('nw_host'),
      ...(st?{ip:val('nw_ip').trim(),gateway:val('nw_gw').trim(),subnet:val('nw_sn').trim(),
             dns1:val('nw_dns1').trim(),dns2:val('nw_dns2').trim()}
         :{ip:'',gateway:'',subnet:'',dns1:'',dns2:''})},
    ntp:{enabled:chk('nw_ntp'),use_dhcp:chk('nw_ntpdhcp'),server:val('nw_ntps'),
      // The dropdown value is an IANA name; the firmware only understands the POSIX string.
      ...(val('nw_tz')==='__custom'?{timezone:val('nw_tzcustom'),timezone_name:''}
         :{timezone:TZBYNAME[val('nw_tz')],timezone_name:val('nw_tz')})}};
  if(val('nw_pw'))body.wifi.password=val('nw_pw');
  const r=await patch(body);
  if(!r.ok){say('#nw_msg','err',esc(r.why));return}
  say('#nw_msg','ok','Saved.'+(r.body.reboot_required?' The network settings take effect after a restart.':''));
}
async function saveAccess(){
  const body={security:{read_only_mode:!chk('ac_ctl')},control:{inverter_writes_enabled:chk('ac_iw')}};
  if(val('ac_user').trim())body.security.admin_username=val('ac_user').trim();
  if(val('ac_pw'))body.security.admin_password=val('ac_pw');
  const relays=document.querySelectorAll('[data-role]');
  if($('#ac_rl'))body.relays={enabled:chk('ac_rl'),
    roles:[...relays].map(e=>e.value)};
  // Against what the bridge does NOW, fetched fresh: this page's cfg is as old as its last own
  // save, and another tab (or Home Assistant) may have closed a gate since -- a Save from here
  // would then reopen it without a word. The cached copy only when the fetch fails.
  let fresh=cfg;
  try{fresh=await getJson('/api/v1/config')}catch(e){}
  const was=controlState(fresh);
  const now={ctl:!body.security.read_only_mode,iw:body.control.inverter_writes_enabled,
    rl:body.relays?body.relays.enabled:was.rl,roles:body.relays?body.relays.roles:was.roles};
  const ask=controlConfirmText(was,now);
  if(ask&&!confirm(ask))return;
  const r=await patch(body);
  if(!r.ok){say('#ac_msg','err',esc(r.why));return}
  paintBridge();
  say('#ac_msg','ok','Saved and applied.');
}
// The extra device rows as the API stores them, in the one shape this page writes back.
function rowsOf(c){
  return ((c&&c.additional_devices)||[]).map(d=>({driver_id:d.driver_id,label:d.label||'',options:{...(d.options||{})}}));
}
function sameRow(a,b){return !!a&&!!b&&JSON.stringify(a)===JSON.stringify(b)}
// additional_devices is replaced whole by the API, so every change to it travels as the whole
// array. Built from this page's copy of the config, which is as old as its own last save, it
// would write back whatever another tab had changed since (a removed row would return, a
// removal by position would hit the row that moved into it). So the rows are read fresh right
// before each write, and cfg with them. When that read fails the write is refused (null):
// falling back to the cached copy would be the very write this exists to stop.
async function freshRows(){
  try{cfg=await getJson('/api/v1/config')}catch(e){return null}
  return rowsOf(cfg);
}
const ROWS_UNREAD='The bridge did not answer when asked for its current list of inverters, so nothing was changed. Try again.';
async function saveDevice(slot){
  // A slot the bridge could not name. Every started device is in the plan, so this should not
  // happen -- but the arithmetic below would quietly write nothing and report success.
  if(slot<0){say('#dv_msg','err','The bridge did not say which configured row this inverter came from, so this cannot be saved. Restarting it will re-establish that.');return}
  const opts=readOpts('dv_o_');
  let body;
  if(slot===0)body={driver:{id:val('dv_drv'),label:val('dv_label'),...(Object.keys(opts).length?{options:opts}:{})}};
  else{
    // The array travels whole: the stored list, read fresh, with this one row rewritten -- never
    // the DOM of the other rows. The row this form was opened on must still be the one at that
    // position; if another tab moved or changed it, writing here would overwrite the wrong one.
    const idx=slot-1, was=rowsOf(cfg)[idx], row={driver_id:val('dv_drv'),label:val('dv_label'),options:opts};
    const arr=await freshRows();
    if(!arr){say('#dv_msg','err',ROWS_UNREAD);return}
    if(!sameRow(was,arr[idx])){
      // The form closes: left open on the new cfg, a second Save would no longer see a
      // difference and would write this draft over the change made elsewhere.
      devDraft=null;panel=null;invNextMs=0;await loadInverters(true);
      alert('This inverter was changed or moved elsewhere since this page read it, so nothing was saved. The list is reloaded; open it again to see what is stored now.');
      return;
    }
    arr[idx]=row;
    body={additional_devices:arr};
  }
  const problem=addressProblem(body);
  if(problem){say('#dv_msg','err',esc(problem));return}
  const r=await patch(body);
  if(!r.ok){say('#dv_msg','err',esc(r.why));return}
  // Said twice: at once, because the reload is 1+3N requests on a busy board, and again after
  // it, because the reload redraws the panel the first one was written into.
  say('#dv_msg','ok','Saved. Takes effect after a restart.');
  invNextMs=0;await loadInverters(true);
  say('#dv_msg','ok','Saved. Takes effect after a restart.');
}
/// Whether a second row of this driver can run at all, straight from the driver list. Absent on
/// a bridge on firmware without the field, where the benefit of the doubt is the right default:
/// the firmware still refuses the row at boot and says why, which is worse than being told now
/// but better than a page that forbids something the bridge allows.
function canShare(drvId){
  const d=((drivers&&drivers.drivers)||[]).find(x=>x.id===drvId);
  return !d||d.supports_multiple_devices!==false;
}
/// What the firmware would refuse, or accept and then quietly skip at boot -- said here, next
/// to the field, rather than as `additional_devices[2].driver_id` under a Save button.
function addressProblem(body){
  const seen={};
  // Drivers that poll one device per bridge, by row. planDevices() refuses the SECOND one and
  // lets the first keep the bus, which is the same order this walks in.
  const exclusive={};
  const rowOf=(drvId,options)=>{
    const drv=((drivers&&drivers.drivers)||[]).find(x=>x.id===drvId);
    for(const o of ((drv&&drv.options)||[])){
      const v=String((options||{})[o.key]??'').trim();
      if(o.allowed_values&&o.allowed_values.includes('')&&v==='')
        return 'choose a '+o.display_name.toLowerCase()+' — leaving it unset silently uses the driver default.';
    }
    return null;
  };
  const add=(drvId,options,who)=>{
    const bad=rowOf(drvId,options);
    if(bad)return who+': '+bad;
    // The ADDRESS alone, not the address per driver. There is one RS485 bus, and two units
    // answering to the same number collide on it whichever driver is polling them. More than
    // one Modbus driver is compiled in, and they all draw from the same 1-247 numbering, so
    // keying on driver+address would let the likeliest real collision through.
    //
    // Resolved through addressOf(), which falls back to the DECLARED DEFAULT the way
    // DriverDescriptor::optionOr does: stored options alone miss a unit answering at its default.
    //
    // Said here rather than discovered at boot. A row of an exclusive driver is accepted by the
    // API, persisted, and then skipped by planDevices() after the restart. Checked before the
    // address, because for such a row the address is beside the point: it cannot start at any.
    if(!canShare(drvId)){
      if(exclusive[drvId])return who+' cannot run beside '+exclusive[drvId].toLowerCase()+
        ': this driver polls one device per bridge. The second row is skipped at boot.';
      exclusive[drvId]=who;
    }
    // No false positives from the protocols that do not address this way: an AA55 device is
    // found by serial number and declares no address option at all, so addressOf() returns ''
    // and it never enters the comparison.
    const addr=addressOf(drvId,options);
    if(addr==='')return null;
    const key=addr;
    if(seen[key])return who+' has the same address as '+seen[key]+'. Each inverter on the bus needs its own.';
    seen[key]=who;
    return null;
  };
  const primary=body.driver||(cfg.driver||{});
  let p=add(primary.id,primary.options||(cfg.driver||{}).options,'The first inverter');
  if(p)return p;
  const arr=body.additional_devices||cfg.additional_devices||[];
  for(let i=0;i<arr.length;i++){
    if(!arr[i].driver_id)return 'Inverter '+(i+2)+': pick a driver, or remove the row.';
    p=add(arr[i].driver_id,arr[i].options,'Inverter '+(i+2));
    if(p)return p;
  }
  return null;
}
/// Removes an extra device by its position in the CONFIGURATION, which is the only handle a row
/// that has not started yet has.
///
/// A row added since the last restart is not among the devices that started (invIds), so it has
/// no device id to remove it by.
async function removeExtraAt(idx){
  const was=rowsOf(cfg)[idx];
  if(!was){alert('That row is no longer in the configuration.');return}
  if(!confirm('Remove this inverter from the configuration? Its entities stay in Home Assistant showing their last value.'))return;
  // By position, so the position must still hold the row that was on screen (see freshRows).
  const arr=await freshRows();
  if(!arr){alert(ROWS_UNREAD);return}
  if(!sameRow(was,arr[idx])){
    alert('That row was changed or moved elsewhere since this page read it, so nothing was removed. The list is reloaded; check it and try again.');
    panel=null;invNextMs=0;loadInverters(true);
    return;
  }
  const r=await patch({additional_devices:arr.filter((_,i)=>i!==idx)});
  if(!r.ok){
    // #dv_msg only exists inside deviceForm, and a PENDING row has no form -- just this button,
    // and say() does nothing without its target. A refusal is not exotic: the firmware
    // revalidates every remaining row on any change to the array, so a legacy value in a
    // SIBLING row rejects the removal of an unrelated one.
    if($('#dv_msg'))say('#dv_msg','err',esc(r.why));
    else alert('Could not remove that row: '+r.why);
    return;
  }
  panel=null;invNextMs=0;loadInverters(true);
}
/// The option a driver uses to hold its bus address, or null when it addresses some other way
/// (an AA55 device is found by serial number and declares none).
function addressOptionOf(drvId){
  const drv=((drivers&&drivers.drivers)||[]).find(x=>x.id===drvId);
  return ((drv&&drv.options)||[]).find(o=>o.key==='unit_id'||o.key==='address')||null;
}
/// The address a device actually answers at, resolved the way the FIRMWARE resolves it: the
/// stored option when there is one, and otherwise the option's declared default. See
/// DriverDescriptor::optionOr -- an absent key is not an absent address.
///
/// A primary configured through the wizard carries options:{} and answers at its driver's
/// default (16 for one of them), so a search over stored values alone would see nothing taken.
function addressOf(driverId,options){
  const opt=addressOptionOf(driverId);
  if(!opt)return '';
  const stored=String((options||{})[opt.key]??'').trim();
  return stored!==''?stored:String(opt.default_value??'').trim();
}
// One add at a time: two quick clicks would both read the same list and both pick the same
// free address, which is the collision the picker below exists to prevent.
let addingExtra=false;
async function addExtra(){
  if(addingExtra)return;
  addingExtra=true;
  try{await addExtraOnce()}finally{addingExtra=false}
}
async function addExtraOnce(){
  // Fresh, like every write to this array (freshRows): the free address below is picked from it.
  const arr=await freshRows();
  if(!arr){alert(ROWS_UNREAD);return}
  if(arr.length+1>=((S&&S.bridge&&S.bridge.max_devices)||8)){alert('This firmware polls at most '+((S&&S.bridge&&S.bridge.max_devices)||8)+' inverters.');return}

  // The row has to arrive COMPLETE: the firmware refuses an extra device that names no driver
  // ("additional_devices[N].driver_id: must name a driver").
  //
  // The primary's driver is the guess, because a second inverter on one bus is usually another
  // of the same, and it is one dropdown away from being changed. What must NOT be guessed is
  // the address: leaving it at the driver's default puts it on top of the primary, and two
  // units answering to one address destroy each other's replies. So the first free one is
  // picked here, by the same reading of the options that addressProblem() uses to complain.
  const primary=(cfg.driver||{}).id||'';
  if(!primary){alert('Choose a driver for the first inverter before adding a second.');return}
  // When the primary's driver polls one device per bridge the guess is guaranteed wrong: the
  // row would be accepted, persisted, and then skipped at the restart. Refuse it here instead.
  if(!canShare(primary)){
    alert('This driver polls one inverter per bridge, so a second row of it would never start. '
      +'Change the first inverter to a driver that shares the bus, or use a second bridge.');
    return;
  }
  // The driver list says which option holds an address. Without it the new row would get the
  // driver's default, straight onto the primary: refuse until it has loaded.
  if(!drivers){alert('Still reading the driver list. Try again in a moment.');return}
  const opt=addressOptionOf(primary);
  const options={};
  if(opt){
    const taken=new Set([[primary,(cfg.driver||{}).options],
                         ...arr.map(d=>[d.driver_id,d.options])]
      .map(([id,o])=>addressOf(id,o)).filter(v=>v!==''));
    let next=Number(opt.default_value||1);
    const ceiling=Number(opt.max_value||247);
    while(taken.has(String(next))&&next<=ceiling)next++;
    // Running off the end must not fall back to a taken address, silently.
    if(next>ceiling){alert('Every bus address in this driver’s range is already in use.');return}
    options[opt.key]=String(next);
  }
  arr.push({driver_id:primary,label:'',options});
  const r=await patch({additional_devices:arr});
  if(!r.ok){alert('Could not add a row: '+r.why);return}
  invNextMs=0;await loadInverters(true);
  alert('A row was added'+(opt?' at address '+options[opt.key]:'')+
        '. Open “Name, driver and address” on it to set the make and the name, then restart.');
}
async function saveUpdateCheck(on){
  const r=await patch({updates:{check_enabled:on}});
  const m=$('#upd_toggle_msg');
  if(!r.ok){$('#upd_en').checked=!on;m.textContent='Could not save: '+r.why;announce(m.textContent,true);return}
  m.textContent=on?'Checking for updates is on.':'Checking for updates is off.';announce(m.textContent);
}
// Work a restart would cut off, as words for the confirmation; empty when nothing is running.
function busyWork(){
  return [wizReport&&wizReport.busy&&'a device search',capTimer&&'a bus capture',
    dcapTimer&&'a driver capture',uploading&&'a firmware upload',
    Object.values(baRuns).some(r=>r.step==='busy')&&'a bus address change']
    .filter(Boolean);
}
async function reboot(sel){
  const busy=busyWork();
  if(busy.length&&!confirm('Restarting stops '+busy.join(' and ')+', still running. Restart anyway?'))return;
  const r=await authFetch('/api/v1/actions/reboot',{method:'POST'});
  if(!r.ok&&r.status!==202){say(sel,'err',r.networkError?esc(r.why):'Restart refused: '+esc(httpWhy(r)));return}
  pending=[];$('#pending').classList.add('hide');
  restarting=Date.now();
  say(sel,'ok','Restarting. This page reloads by itself when the bridge is back, usually within 30 s.');
}
// The one action here nothing can undo, so it asks for a word rather than an OK: a confirm()
// is clicked through by habit. The prompt states both what is lost and the backup as the way back.
async function factoryReset(){
  const typed=prompt('This erases every setting: WiFi, the admin password, the inverters, MQTT, everything. '
    +'The bridge then restarts into its setup portal. It cannot be undone; a downloaded backup (with passwords) '
    +'is the only way to get this configuration back.\n\nType ERASE to go ahead.');
  if(typed===null)return;
  if(typed.trim().toUpperCase()!=='ERASE'){say('#fr_msg','err','Nothing was erased: that was not ERASE.');return}
  const r=await authFetch('/api/v1/actions/factory-reset',{method:'POST'});
  if(!r.ok){say('#fr_msg','err',r.networkError?esc(r.why):'Not erased: '+esc(httpWhy(r)));return}
  // An alert, deliberately, unlike the refusals above: this is the last thing this page will
  // ever say about this bridge, and a message inside the card can be wiped by the repaint that
  // a last answer from the bridge still triggers.
  alert('Erased. The bridge is restarting into its setup portal, and this page will lose it. '
    +'Join the Heliograph-Setup WiFi network to set it up again.');
}

// One request in flight per polling loop. setInterval fires every second whether or not the last
// request came back, and on a weak WiFi link one can take up to its 10 s timeout: a capture or a
// search would stack up to ten requests on a board that is also driving the bus. A tick that
// finds the previous one still running is skipped; the next one after it answers goes out.
// The guard is per loop, so a NEW loop (a second search, a second capture) has its own -- and a
// tick of the old one can still be out when the new one starts. Every loop therefore checks after
// each await that it is still the current one (`wizPoll!==me` and the like) before it touches
// shared state: an old answer arriving late would otherwise stop the new loop and paint its own
// result over it.
function guarded(fn){
  let busy=false;
  return async()=>{if(busy)return;busy=true;try{await fn()}finally{busy=false}};
}

// ---------------- discovery wizard ----------------
let wizStep=1, wizPoll=null, wizChosen=null, wizReport=null, wizOptions={}, wizFound={},
    wizSavedSerial=null, wizStoredDriverId=null, wizStoredOptions={}, wizStopped=null;
// Step 5 polls the configuration the bridge is running NOW (the new driver only exists after a
// restart), so it is a check that the bus is alive, not a test of the choice -- and is named so.
const STEPS=['Mode','Probing','Candidates','Confirm','Bus check','Save'];
// What a discovery score means, in words. 80 is DiscoveryConfig::minConfidence, the score below
// which the bridge never picks a driver on its own; the number stays in the details.
function matchWord(score){return score>=80?'Strong match':score>=50?'Possible match':'Weak match'}
function stepBar(){
  return '<ol aria-label="Steps" style="display:flex;gap:6px;flex-wrap:wrap;margin:0 0 16px;padding:0;list-style:none">'+STEPS.map((n,i)=>
    `<li class="tag"${i+1===wizStep?' aria-current="step"':''} style="${i+1===wizStep?'border-color:var(--acc);color:var(--fg);font-weight:600':''}">${i+1}. ${n}</li>`).join('')+'</ol>';
}
function wizardHtml(){
  if(baRuns.wiz)return baHtml('wiz');
  let h=stepBar();
  if(wizStep===1){
    h+=`<h3>Find what is on the bus</h3>
    <div class="hint">Check the wiring and the 120 Ω termination first: an unterminated bus at the end of a long cable is the most common reason nothing answers.</div>
    <div class="hint" style="margin-top:8px"><b>Quick</b> tries each auto-detectable driver once, on its own recommended line settings and its own default address — a few seconds. <b>Extended</b> also tries every profile and <b>sweeps addresses 1–9 and 247</b>, which is what finds a chain of inverters rather than only the one at the default address. Budget a minute. Polling stops for the whole run either way.</div>
    <div class="hint" style="margin-top:8px">Probing never writes a register and never starts or stops the inverter. One exception, and it is not new: on protocols where the bridge registers devices, being discovered means being handed a bus address — there is no read-only way to find such a device at all.</div>
    <div class="acts">
      <button onclick="startDiscovery(false)">Run quick discovery</button>
      <button class="alt" onclick="startDiscovery(true)">Run extended discovery</button>
      <button class="alt" onclick="wizStep=4;paintInverters()">Skip — choose a driver myself</button>
    </div>
    <div id="wz_msg" class="msg hide"></div>`;
    if((baMaps||[]).length)h+=`<div class="hair"><h4>Several new inverters, all still on address 1?</h4>
      <div class="hint">Connect them one at a time and give each its own address from here. This works for ${baMapNames()}, and it does write to the inverter.</div>
      <div class="acts"><button class="alt" data-act="ba" data-val="open">Set up a chain</button></div></div>`;
  }else if(wizStep===2){
    if(!wizStopped)h+=`<h3>Probing</h3><div class="hint">Talking to the bus… normal polling is paused.</div>
      <div class="hint">${esc(wizReport?wizReport.status:'starting')}${wizReport&&wizReport.elapsed_ms?' · '+Math.round(wizReport.elapsed_ms/1000)+' s':''}</div>`;
    else h+=`<h3>Search stopped</h3><div class="msg err">${esc(wizStopped)}</div>
      <div class="acts"><button onclick="wizStep=1;wizStopped=null;paintInverters()">Start over</button></div>`;
  }else if(wizStep===3){
    const c=(wizReport&&wizReport.candidates)||[];
    const swept=(wizReport&&wizReport.swept_addresses)||[];
    const sweptText=swept.length?`Addresses ${esc(swept.join(', '))}, and each driver's own default were tried.`:'';
    h+=`<h3>What answered</h3><div class="hint">${esc(wizReport?wizReport.reason:'')}</div>`;
    if(!c.length)h+=`<div class="hint" style="margin-top:8px">Nothing was identified. ${sweptText||'The quick scan only tries each driver\u2019s default line speed and default address — run the <b>extended</b> scan to try all of them, and addresses 1–9 and 247.'} Then check the wiring: A/B swapped is the most common cause, then termination, then a missing ground.</div>`;
    const unk=(wizReport&&wizReport.unidentified_addresses)||[];
    if(unk.length){
      h+=`<div class="msg err" style="display:block"><b>Traffic at ${unk.length===1?'an address':'addresses'} with no device identified.</b>
        <ul style="margin:8px 0 0 20px">${unk.map(u=>`<li>Address <b>${esc(u.address)}</b> (${esc(u.driver_id)}): ${esc(u.note)}</li>`).join('')}</ul>
        <div class="hint">On a chain of identical inverters this usually means two are still on the same address — their replies collide. Put one unit on the bus at a time to confirm, then reassign.</div></div>`;
    }
    // Devices, not cards: two drivers can both claim one physical inverter, and telling someone
    // to add "3 devices" when two of the cards are one unit produces the duplicate-id collision
    // the boot loop refuses.
    const deviceCount=new Set(c.map(x=>x.driver_id+'@'+(x.address??''))).size;
    if(deviceCount>1)h+=`<div class="hint" style="margin-top:8px">${esc(deviceCount)} devices answered. ${sweptText} This configures one — add the rest afterwards, using the addresses below.</div>`;
    if(wizReport&&wizReport.candidates_omitted>0)h+=`<div class="hint">${esc(wizReport.candidates_omitted)} further lower-scoring candidate(s) are not shown.</div>`;
    for(const x of c){
      // What a person needs to choose, first and in words: what it is, how sure the bridge is,
      // where it answered. The protocol evidence a contributor reads is one click further down.
      const who=[x.detected_manufacturer,x.detected_model].filter(Boolean).join(' ');
      // The score is not the whole rule: the bridge also refuses to pick when another driver
      // comes within 20 points (DiscoveryConfig::minMargin). Two "Strong match" tags side by
      // side would hide exactly that, so the close call is said on the card.
      const rival=c.find(y=>y!==x&&y.driver_id!==x.driver_id&&Math.abs(y.confidence-x.confidence)<20);
      h+=`<div style="border:1px solid var(--line);border-radius:8px;padding:12px;margin-top:12px">
        <div class="between"><h4>${esc(x.display_name)}</h4><span class="tag">${esc(matchWord(x.confidence))}</span></div>
        <div style="margin-top:6px">${who?'It reported itself as <b>'+esc(who)+'</b>':'It answered in this protocol, without naming a model'}${
          x.address!=null?', at bus address <b>'+esc(x.address)+'</b>':''}${x.serial_number?', serial '+esc(x.serial_number):''}.${
          x.consistent?'':' <b>It answered differently the second time</b>, so treat this one with care.'}${
          rival?' '+esc(rival.display_name)+' matched almost as well — compare the two before choosing.':''}</div>
        <details style="margin-top:8px"><summary style="cursor:pointer;color:var(--mid)">How ${esc(x.display_name)} was found</summary>
        <table>
        <tr><th scope="row" class="dim">Score</th><td>${esc(x.confidence)}/100</td></tr>
        <tr><th scope="row" class="dim">Driver</th><td>${esc(x.driver_id)} <span class="tag">${esc(x.support_level)}</span></td></tr>
        <tr><th scope="row" class="dim">Bus address</th><td>${x.address!=null?'<b>'+esc(x.address)+'</b>'
          :(swept.length?'<span class="dim">assigned by the protocol</span>'
                        :'<span class="dim">not probed — the quick scan does not sweep addresses</span>')}</td></tr>
        <tr><th scope="row" class="dim">Line settings tried</th><td>${x.serial_profile?`${esc(x.serial_profile.baud_rate)} ${esc(x.serial_profile.data_bits)}${esc(String(x.serial_profile.parity)[0].toUpperCase())}${esc(x.serial_profile.stop_bits)}, timeout ${esc(x.serial_profile.response_timeout_ms)} ms`:'—'}</td></tr>
        <tr><th scope="row" class="dim">Replied</th><td>${x.responded?'yes':'no'}</td></tr>
        <tr><th scope="row" class="dim">Checksum valid</th><td>${x.checksum_valid?'yes':'no'}</td></tr>
        <tr><th scope="row" class="dim">Repeat probe agreed</th><td>${x.consistent?'yes':'<b>no — score halved</b>'}</td></tr>
        <tr><th scope="row" class="dim">Detected</th><td>${esc(x.detected_manufacturer||'—')} ${esc(x.detected_model||'')}</td></tr>
        <tr><th scope="row" class="dim">Serial number</th><td>${esc(x.serial_number||'—')}</td></tr>
        <tr><th scope="row" class="dim">Evidence</th><td>${(x.evidence||[]).map(e=>'· '+esc(e)).join('<br>')||'—'}</td></tr>
        </table></details>
        <div class="acts"><button data-act="wiz-pick" data-val="${esc(x.driver_id)}" data-opts="${esc(JSON.stringify(x.options||{}))}">Choose this device</button></div>
      </div>`;
    }
    h+=`<div class="acts"><button class="alt" onclick="wizStep=1;paintInverters()">Back</button></div>`;
    // Discovery finished and named nothing: a raw capture is the next real step, and the first
    // thing docs/adding-a-device.md asks a contributor for.
    if(!c.length)h+=`<div class="hair">${captureHtml()}</div>`;
  }else if(wizStep===4){
    h+=`<h3>Confirm</h3>
      <div class="hint">Nothing is saved until the last step. An uncertain match is never selected for you: reading the wrong register map produces believable numbers. Which is why the map is a field here and not an assumption — probing identifies the protocol, never the model.</div>
      <label for="wz_drv">Driver</label><select id="wz_drv" onchange="wizRenderOpts()"></select>
      <div id="wz_opts" data-form="wiz"></div>
      <div id="wz_note" class="msg hide"></div>
      <div class="acts">
        <button id="wz_go" onclick="wizConfirm()">Confirm</button>
        <button class="alt" onclick="wizStep=3;paintInverters()">Back</button></div>`;
  }else if(wizStep===5){
    h+=`<h3>Is the bus alive?</h3>
      <div class="hint">One poll with what the bridge is <b>running now</b> — the driver you chose only starts after the restart, so this cannot test it. It answers one question: does the configuration running now get a reply. Whether the choice is right shows after the restart, in the readings the inverter publishes.</div>
      <div id="wz_tp" class="hint">Polling…</div>`;
  }else if(wizStep===6){
    h+=`<h3>Saved</h3><div class="hint">The driver is stored. It takes effect after a restart.</div>`;
    if(wizSavedSerial&&wizSavedSerial.override)h+=`<div class="hint">This device answered at <b>${esc(wizSavedSerial.baud_rate)} ${esc(wizSavedSerial.data_bits)}${esc(String(wizSavedSerial.parity)[0].toUpperCase())}${esc(wizSavedSerial.stop_bits)}</b>, which is not this driver's default, so those line settings were saved with it. Change or clear that under <h3>Bus &amp; polling</h3>.</div>`;
    if(wizSavedSerial&&wizSavedSerial.override===false)h+=`<div class="hint">This device answered at the driver's own default, so no line override is stored — the driver decides. Any override left from an earlier run has been switched off.</div>`;
    h+=`<div class="acts"><button onclick="reboot('#wz_msg')">Restart now</button>
      <button class="alt" onclick="panel=null;paintInverters()">Later</button></div>
      <div id="wz_msg" class="msg hide"></div>`;
  }
  return h;
}
function wizPick(id,options){wizChosen=id;wizFound=options||{};wizStep=4;paintInverters()}
async function startDiscovery(extended){
  panel='wiz';
  // An inverter that was told to move and is not saved yet must not be lost to a search.
  if(baRuns.wiz&&['busy','stuck','unsaved'].includes(baRuns.wiz.step)){paintInverters();return}
  delete baRuns.wiz;
  // wizFound is cleared here: it outranks the stored configuration in the confirm step, so a
  // leftover address would propose a device nobody chose.
  wizStep=2;wizReport=null;wizChosen=null;wizFound={};paintInverters();
  const r=await authFetch('/api/v1/actions/discover'+(extended?'?extended=true':''),{method:'POST'});
  if(r.cancelled||r.status===401){wizStep=1;paintInverters();say('#wz_msg','err',r.cancelled?'Sign-in cancelled. Nothing was searched.':'Sign-in was not accepted.');return}
  if(!r.ok&&r.status!==202){wizStep=1;paintInverters();alert('Could not start discovery: '+httpWhy(r));return}
  clearInterval(wizPoll);
  // A bridge that restarted mid-search, or dropped off the network, would leave "Probing" on
  // screen for good. A minute without an answer, or a search still running after twenty minutes
  // (an extended one takes about a minute at worst, docs/rest-api.md), ends it with the reason.
  const started=Date.now();
  let lastAnswer=started;
  // wizReport goes with it: a last "busy" left behind would still read as a search in progress.
  const giveUp=why=>{clearInterval(me);if(wizPoll!==me)return;wizPoll=null;wizReport=null;wizStopped=why;paintInverters()};
  wizStopped=null;
  const me=wizPoll=setInterval(guarded(async()=>{
    let rep;
    try{rep=await getJson('/api/v1/discovery');lastAnswer=Date.now()}
    catch(e){
      if(Date.now()-lastAnswer>60000)giveUp('No answer from the bridge for a minute, so this search is lost. Start over once the bridge is back.');
      return;
    }
    if(wizPoll!==me){clearInterval(me);return}
    wizReport=rep;
    if(wizReport.busy){
      if(Date.now()-started>20*60000){giveUp('Still searching after 20 minutes, which no search takes. The bridge may be stuck: restart it, then start over.');return}
      if(panel==='wiz')paintInverters();return;
    }
    clearInterval(wizPoll);wizPoll=null;
    if(wizReport.auto_selected){wizChosen=wizReport.selected_driver_id;wizFound=wizReport.selected_options||{}}
    wizStep=3;paintInverters();
  }),1000);
}
async function wizLoadDrivers(){
  const sel=$('#wz_drv');
  if(!sel)return;
  if(!drivers)drivers=await getJson('/api/v1/drivers');
  if(!cfg)cfg=await getJson('/api/v1/config');
  wizStoredDriverId=cfg.driver.id;wizStoredOptions=cfg.driver.options||{};
  sel.innerHTML=(drivers.drivers||[]).map(x=>
    `<option value="${esc(x.id)}" ${x.id===wizChosen?'selected':''}>${esc(x.display_name)} (${esc(x.support_level)})</option>`).join('');
  wizRenderOpts();
}
function wizRenderOpts(){
  const box=$('#wz_opts');if(!box)return;
  const id=($('#wz_drv')||{}).value;
  const drv=((drivers&&drivers.drivers)||[]).find(x=>x.id===id);
  // Seeded from what is STORED when this is the driver already configured, so re-running the
  // wizard does not rewrite a working set of options back to the declared defaults. What the
  // device ANSWERED at wins over both -- that is the whole point of sweeping.
  const stored=(id===wizStoredDriverId)?wizStoredOptions:{};
  const merged={...stored,...(id===wizChosen?wizFound:{})};
  box.innerHTML=optionFields(drv,merged,'wz_o_');
  gateForms();
}
function wizConfirm(){
  // Captured on the way out: the step change replaces this subtree, so reading the fields later
  // would silently save nothing.
  wizChosen=($('#wz_drv')||{}).value||null;
  wizOptions=readOpts('wz_o_');
  wizStep=5;paintInverters();testPoll();
}
async function testPoll(){
  const r=await authFetch('/api/v1/actions/poll',{method:'POST'});
  const el=()=>$('#wz_tp');
  if(!r.ok&&r.status!==202){if(el())el().textContent='Poll refused: '+httpWhy(r);return}
  // The poll runs on the RS485 task and re-registers first -- three bus transactions before the
  // measurement. 1500 ms showed the pre-poll state.
  setTimeout(async()=>{
    let s;try{s=await getJson('/api/v1/status')}catch(e){return}
    const p=s.measurements&&s.measurements['ac.power.total'];
    if(!el())return;
    el().innerHTML=`Inverter online: <b>${esc(s.device.online)}</b> · data valid: <b>${esc(s.device.data_valid)}</b><br>
      AC power: <b>${p&&p.value!==null?esc(p.value)+' W':'unknown'}</b> · serial: <b>${esc(s.device.serial_number||'—')}</b>
      <div class="acts"><button onclick="saveDriver()">Save this driver</button></div>`;
  },3000);
}
/// What to store for the line, given the candidate that answered.
///
/// Extended discovery tries every profile a driver advertises, so a device can reply at one the
/// driver does not lead with; saving the driver alone then means the next boot configures the
/// driver's first profile and the bus goes quiet. Returns {override:false} rather than null when
/// the match IS the default -- a PATCH without `serial` leaves the stored value alone, so
/// omitting the key could never switch an earlier override off.
async function discoveredSerialOverride(id){
  const cand=((wizReport&&wizReport.candidates)||[]).find(c=>c.driver_id===id);
  const found=cand&&cand.serial_profile;
  if(!found)return null;
  if(!drivers){try{drivers=await getJson('/api/v1/drivers')}catch(e){return null}}
  const drv=((drivers.drivers)||[]).find(d=>d.id===id);
  const def=drv&&(drv.serial_profiles||[])[0];
  if(!def)return null;
  if(def.baud_rate===found.baud_rate&&def.parity===found.parity&&
     def.data_bits===found.data_bits&&def.stop_bits===found.stop_bits)return {override:false};
  return {override:true,baud_rate:found.baud_rate,parity:found.parity,
          data_bits:found.data_bits,stop_bits:found.stop_bits};
}
async function saveDriver(){
  if(!wizChosen){alert('No driver selected.');wizStep=4;paintInverters();return}
  const body={driver:{id:wizChosen}};
  if(Object.keys(wizOptions).length)body.driver.options=wizOptions;
  const serial=await discoveredSerialOverride(wizChosen);
  if(serial)body.serial=serial;
  const r=await patch(body);
  if(!r.ok){alert('Save failed: '+r.why);return}
  wizSavedSerial=serial;wizStep=6;paintInverters();
}

// ---------------- bus addresses ----------------
// Gives an inverter another Modbus address: a whole chain, one new inverter at a time (in the
// wizard), or one that is already configured (on its card). Same steps, one run per panel:
//
//   look -> busy -> found -> busy -> saved       and, when the write is in doubt or the
//                              \-> stuck/unsaved  configuration could not be written
//
// The firmware does the checking (docs/rest-api.md, "Changing a bus address"). What is left to
// the page: one confirmation per inverter, never sending the write again by itself, and never
// letting go of an inverter that moved before the configuration knows.
let baMaps=null;   // register maps that can do this, from the bridge; null until read
let baLast=null;   // the bridge's last report, for a change that an earlier page did not finish
const baRuns={};   // by panel: 'wiz' for a chain, 'a:<config row>' for one inverter
const baMapNames=()=>(baMaps||[]).map(m=>esc(m.display_name)).join(', ');
const controlOn=()=>!!cfg&&(cfg.security||{}).read_only_mode===false;
/// The driver that reads this register map.
function baDriver(map){
  return ((drivers&&drivers.drivers)||[]).find(d=>(d.options||[])
    .some(o=>o.key==='profile'&&(o.allowed_values||[]).includes(map)));
}
/// Every configured row with the address it answers at. slot 0 is `driver`.
function baRows(){
  const d=cfg.driver||{};
  return [{driver_id:d.id||'',options:{...(d.options||{})}},...rowsOf(cfg)]
    .map((r,slot)=>({slot,driver_id:r.driver_id,options:r.options,addr:addressOf(r.driver_id,r.options)}))
    .filter(r=>r.driver_id);
}
const baRowAt=(addr,map)=>baRows().find(r=>r.addr===String(addr)&&(!map||r.options.profile===map));
/// The first address no configured row uses, from 2: a new inverter arrives on 1.
function baFree(){let n=2;while(n<247&&baRowAt(n))n++;return n}
/// The PATCH that records this run's inverter at its new address, or the reason there is none.
/// Asked before the write as well as after it, so that a save cannot fail on something that was
/// already known while the inverter was still where it was.
function baBody(r){
  const max=(S&&S.bridge&&S.bridge.max_devices)||8, rows=baRows(), drv=baDriver(r.map);
  const opt=drv&&addressOptionOf(drv.id);
  if(!opt)return {problem:'This firmware has no driver for that register map.'};
  if(baRowAt(r.to))return {problem:'Address '+r.to+' already belongs to an inverter in the configuration.'};
  let body;
  if(r.chain){
    if(rows.length>=max)return {problem:'This bridge polls at most '+max+' inverters. The next one needs a second bridge.'};
    const options={profile:r.map,[opt.key]:String(r.to)};
    body=(cfg.driver||{}).id?{additional_devices:[...rowsOf(cfg),{driver_id:drv.id,label:'',options}]}
      :{driver:{id:drv.id,options}};
  }else{
    // Found by its address, not by its position: another tab may have moved the rows.
    const row=baRowAt(r.from,r.map);
    if(!row)return {problem:'The configuration no longer has this inverter at address '+r.from+'.'};
    const options={...row.options,[opt.key]:String(r.to)};
    if(row.slot===0)body={driver:{id:row.driver_id,options}};
    else{const arr=rowsOf(cfg);arr[row.slot-1].options=options;body={additional_devices:arr}}
  }
  const problem=addressProblem(body);
  return problem?{problem}:{body};
}
/// Why a chain cannot take another inverter now, or ''.
function baBlocked(){
  const max=(S&&S.bridge&&S.bridge.max_devices)||8;
  // An empty driver id means the firmware picked one. If that one is being answered, filling in
  // the first row here would silently replace a working inverter.
  if(!(cfg.driver||{}).id&&((S&&S.totals)||{}).devices_answering)
    return 'This bridge already reads an inverter with a driver it picked by itself. Choose that driver under “Name, driver and address” on its card first.';
  if(baRows().length>=max)return 'This bridge polls at most '+max+' inverters, and that many are configured. The next one needs a second bridge.';
  if(baRowAt(1))return 'An inverter in the configuration is on address 1, and a new one arrives on 1 as well. Move that one first, with “Change bus address” on its card.';
  return '';
}
const baCan=slot=>slot>=0&&!!cfg&&!!drivers&&(baMaps||[]).some(m=>m.id===storedRow(slot).options.profile);
function baButton(slot,name){
  if(!baCan(slot))return '';
  const open=panel==='a:'+slot, t=open?'Close bus address':'Change bus address';
  return `<button class="alt sm" data-act="panel" data-val="a:${slot}" aria-label="${t} of ${esc(name)}">${t}</button>`;
}
/// An address change this page did not see the end of: it was closed or reloaded half-way. Always
/// to be checked again first, because the report can be old and the inverter moved since.
function baLeft(){
  const l=baLast;
  if(!l||!l.expected_serial||!(l.action==='verify'||l.status==='requested'||l.written)||baRowAt(l.to))return null;
  return {map:l.profile,from:l.from,to:l.to,serial:l.expected_serial,chain:!baRowAt(l.from,l.profile),
    step:'stuck',msg:'An earlier address change is not in the configuration yet. Check where the inverter is now.'};
}
/// The run belonging to the inverter on this row. Rows can shift under a run, so it is found by
/// the inverter's map and address and not by where its card was.
function baCardRun(key){
  const slot=Number(key.slice(2)), st=storedRow(slot), addr=addressOf(st.drv,st.options);
  let r=Object.values(baRuns).find(x=>!x.chain&&x.map===st.options.profile&&
    (addr===String(x.from)||(addr===String(x.to)&&(x.step==='saved'||x.step==='unsaved'))));
  const left=baLeft();
  if(r)delete baRuns[r.key];
  if(!r&&left&&!left.chain&&left.map===st.options.profile&&String(left.from)===addr)r=left;
  if(!r||r.step==='look')r={step:'look',map:st.options.profile,from:Number(addr),msg:r&&r.msg};
  return baRuns[key]=Object.assign(r,{key,chain:false,extra:slot>0,done:r.done||[]});
}
const BA_WHY={
  no_answer:'Nothing answered. Is the inverter awake (it sleeps without sun), and is it the right way round on A and B?',
  unstable:'The replies are garbled. Most likely two inverters share this address: leave only one of them connected. With one connected, check the cable.',
  no_serial:'It answers, but gives no usable serial number. Without one it cannot be told from another inverter, so nothing is written. Set the address on the inverter itself.',
  serial_mismatch:'Another inverter answered this time, so nothing was written. Leave only one new inverter connected and look again.',
  target_in_use:'Something on the bus already answers at that address, so nothing was written. Choose another one.',
  refused:'The inverter refused the write. Set the address on the inverter itself.',
  read_only_mode:'Allow control was switched off, so nothing was written.',
  transport_error:'The bridge could not use the bus. Try again.'};
const BA_STUCK={
  not_applied:'The inverter still answers at its old address. Some only change over after a restart: switch off both its AC and its DC side, switch it on again, wait until it is awake and check again.',
  no_answer:'It answers at neither address. Wait a minute, or switch it off and on again, and check again.',
  conflict:'Something else answers at the old or the new address. Leave only this new inverter and the ones already set up connected, and check again.'};
function baHtml(key){
  const title=t=>`<h3 id="ba_h" tabindex="-1">${t}</h3>`;
  if(!cfg||!drivers||!baMaps)return title('Bus address')+'<div class="hint">Reading the configuration…</div>';
  const r=key==='wiz'?baRuns.wiz:baCardRun(key);
  const msg=`<div id="ba_msg" class="msg ${r.msg?'err':'hide'}">${esc(r.msg)}</div>`;
  const btn=(act,text,alt)=>`<button${alt?' class="alt"':''} data-act="ba" data-val="${act}">${text}</button>`;
  const needControl=controlOn()?'':`<div class="msg warn"><b>Allow control is off</b>, so nothing can be written. Open Access &amp; safety, tick <i>Allow control</i> and save; the other switches there can stay off. Then come back to the Inverters tab and press <i>${r.key==='wiz'?'Find inverters':'Change bus address'}</i> again: you continue where you were.</div>
      <div class="acts"><button class="alt sm" data-act="tab-panel" data-tab="bridge" data-val="access">Open Access &amp; safety</button></div>`;
  if(r.step==='busy')return title(r.doing==='change'?'Changing the address':r.doing==='save'?'Saving':'Asking the inverter')+
    `<div class="hint">${r.doing==='change'?'Leave the inverter on and connected. This takes about 15 seconds, and up to a minute when it does not answer.'
      :r.doing==='save'?'Storing it in the configuration.':'This takes a few seconds, and up to a minute when it does not answer.'}</div>`;
  if(r.step==='look'){
    const blocked=r.chain?baBlocked():'';
    let h=title(r.chain?(r.done.length?'Connect the next inverter':'Set up a chain'):'Change the bus address');
    if(r.chain){
      h+=`<div class="hint">New inverters all start on address 1. Connect <b>one</b>, give it its own address, then connect the next. The ones already set up can stay connected. An inverter that has its own address already does not need this: use <i>Add one by hand</i>.</div>`;
      if(blocked)return h+`<div class="msg err">${esc(blocked)}</div><div class="acts">${btn('back','Back',true)}</div>`;
      h+=`<label for="ba_map">Register map</label><select id="ba_map">${baMaps.length>1?'<option value="">— choose —</option>':''}${baMaps.map(m=>
        `<option value="${esc(m.id)}"${m.id===r.map?' selected':''}>${esc(m.display_name)}</option>`).join('')}</select>
        <div class="hint">Must match the inverter: the bridge cannot detect the model.</div>`;
    }else h+=`<div class="hint">This inverter is at address <b>${esc(r.from)}</b>. The bridge first reads its serial number there; nothing is written until you confirm.</div>`;
    return h+needControl+`<div class="acts">${btn('look',r.chain?'It is connected — look for it':'Look for it')}${btn('back',r.chain?'Back':'Cancel',true)}</div>${msg}`;
  }
  if(r.step==='found'){
    const m=baMaps.find(x=>x.id===r.map)||{};
    return title('Found one inverter')+`<div style="margin-top:8px">Serial number <b>${esc(r.serial)}</b>, at address <b>${esc(r.from)}</b>.</div>
      <div class="hint">Compare it with the sticker on the inverter. If they differ, stop here and set the address on the inverter itself.</div>
      <label for="ba_to">New address</label><input id="ba_to" type="number" min="1" max="247" value="${esc(r.to)}" autocomplete="off">
      <div class="hint">Leave 1 free: every new inverter arrives on it.</div>
      ${m.verified?'':'<div class="msg warn">Changing the address has not been proven on a real inverter of this type yet.</div>'}
      ${r.extra?'<div class="msg warn">Home Assistant will see this inverter as a new device. Its history stays with the old one.</div>':''}
      ${needControl}<div class="acts">${btn('write','Change the address')}${btn('again',r.chain?'Back':'Cancel',true)}</div>${msg}`;
  }
  if(r.step==='stuck')return title('Not sure where it is')+msg+
    `<div class="hint">Inverter <b>${esc(r.serial)}</b> was told to go from address ${esc(r.from)} to ${esc(r.to)}. Nothing is saved yet. Checking only reads; the write is not sent again.</div>
     <div class="acts">${btn('verify','Check again')}${btn('again','Start over',true)}</div>`;
  if(r.step==='unsaved')return title('Moved, but not saved')+msg+
    `<div class="hint">Inverter <b>${esc(r.serial)}</b> is at address <b>${esc(r.to)}</b> now, but the configuration does not know it yet.</div>
     <div class="acts">${btn('save','Save it')}${btn('again','Start over',true)}</div>`;
  const max=(S&&S.bridge&&S.bridge.max_devices)||8, more=r.chain&&baRows().length<max;
  return title('Saved')+`<ul style="margin:8px 0 0 20px">${r.done.map(d=>`<li>Serial <b>${esc(d.serial)}</b> at address <b>${esc(d.to)}</b></li>`).join('')}</ul>
    <div class="hint">${more?'Connect the next one, or restart the bridge when this was the last. ':''}The bridge starts reading ${r.done.length===1?'it':'them'} after a restart.${
      r.chain&&!more?' This bridge is full: the next inverter needs a second bridge.':''}</div>
    ${controlOn()?`<div class="msg warn">Allow control is still on. If you only needed it for this, turn it off when you are done.</div>
      <div class="acts">${btn('lock','Turn Allow control off',true)}</div>`:''}
    <div class="acts">${more?btn('again','Next inverter'):''}<button${more?' class="alt"':''} data-act="ba" data-val="restart">Restart now</button>${btn('close','Later',true)}</div>${msg}`;
}
/// Moves a run to a step and says so. A run whose panel is closed keeps its place.
function baStep(r,step,msg){
  r.step=step;r.msg=msg||'';
  if(tab!=='inv'||panel!==r.key)return;
  paintInverters();
  // The pressed button is gone. The heading takes the focus, which also reads it out, or it would
  // fall back to the button that closes this panel. Not from a reader who moved on meanwhile.
  const t=$('#ba_h'), at=document.activeElement;
  if(t&&(at===document.body||at.closest('#wizcard,#ba_box')))t.focus()
  const said=r.msg||(step==='look'&&r.chain&&cfg&&drivers&&baMaps?baBlocked():'');
  if(said)announce(said,true);
}
async function baOpen(){
  const r=baRuns.wiz={key:'wiz',chain:true,step:'look',from:1,done:[]};
  baStep(r,'look');
  try{
    if(!cfg)cfg=await getJson('/api/v1/config');
    if(!drivers)drivers=await getJson('/api/v1/drivers');
    baLast=await getJson('/api/v1/bus-address');
    baMaps=baLast.profiles||[];
  }catch(e){}
  if(baRuns.wiz!==r||r.step!=='look')return;
  if(baMaps&&baMaps.length===1)r.map=baMaps[0].id;
  // One that belongs to a configured inverter waits on that inverter's card.
  const left=cfg&&drivers&&baLeft();
  if(left&&left.chain){Object.assign(r,left);baStep(r,'stuck',left.msg);return}
  baStep(r,'look');
}
async function baAct(act){
  const r=baRuns[panel];
  if(act==='open')return baOpen();
  // One press at a time, from before its first await: a second one would change the address the
  // first is still working with.
  if(!r||r.acting)return;
  r.acting=true;
  try{await baDo(r,act)}finally{r.acting=false}
}
async function baDo(r,act){
  if(act==='look'){
    if(r.chain){r.map=val('ba_map');if(!r.map){markBad($('#ba_map'),'Choose the register map first.',$('#ba_msg'));return}}
    return baAsk(r,'identify');
  }
  if(act==='write')return baWrite(r);
  if(act==='verify')return baAsk(r,'verify');
  if(act==='save')return baSave(r);
  if(act==='again'){
    if((r.step==='stuck'||r.step==='unsaved')&&!confirm('Inverter '+r.serial+' may be at address '+r.to+' and is not in the configuration. Start over anyway?'))return;
    baLast=null;
    if(!r.chain){delete baRuns[r.key];if(r.step==='found'||r.key==='wiz')togglePanel(null);else paintInverters();return}
    r.from=1;return baStep(r,'look');
  }
  if(act==='back'){delete baRuns[r.key];if(r.key==='wiz')paintInverters();else togglePanel(null);return}
  if(act==='close'){delete baRuns[r.key];togglePanel(null);return}
  if(act==='restart')return reboot('#ba_msg');
  if(act==='lock'){
    const p=await patch({security:{read_only_mode:true}});
    if(p.ok)paintInverters();
    say('#ba_msg',p.ok?'ok':'err',p.ok?'Allow control is off again.':esc(p.why));
  }
}
async function baWrite(r){
  const to=Number(val('ba_to')), bad=t=>say('#ba_msg','err',esc(t));
  const badTo=t=>markBad($('#ba_to'),t,$('#ba_msg'));
  if(!Number.isInteger(to)||to<1||to>247)return badTo('Choose an address from 1 to 247.');
  if(!r.chain&&to===r.from)return badTo('It is already at address '+to+'.');
  if(!await freshRows())return bad(ROWS_UNREAD);
  r.to=to;
  const {problem}=baBody(r);
  if(problem)return badTo(problem);
  if(to===r.from){
    if(confirm('Leave this inverter on address '+to+'?\n\nThe next new inverter arrives on '+to+' as well, so do this only for the last one.'))return baSave(r);
    return;
  }
  if(!controlOn())return bad('Allow control is off, so nothing can be written.');
  const m=baMaps.find(x=>x.id===r.map)||{};
  if(!confirm('Change the address of this inverter?\n\nSerial number: '+r.serial+'\nOld address: '+r.from+'\nNew address: '+to+
    (to===1?'\n\nEvery new inverter arrives on address 1, so this one would be in the way.':'')+
    (m.verified?'':'\n\nThis has not been proven on a real inverter of this type. If it fails, set the address on the inverter itself.')))return;
  return baAsk(r,'change');
}
/// One request to the bridge, followed until its result is in.
async function baAsk(r,action){
  // Where to go when nothing was written, or when that cannot be known.
  const back=t=>baStep(r,action==='identify'?'look':action==='change'?'found':'stuck',t);
  const lost=t=>baStep(r,action==='identify'?'look':'stuck',t);
  r.doing=action;baLast=null;baStep(r,'busy');
  const q=new URLSearchParams({action,profile:r.map,from:r.from});
  if(action!=='identify'){q.set('to',r.to);q.set('serial',r.serial)}
  if(action==='change'&&!(baMaps.find(m=>m.id===r.map)||{}).verified)q.set('allow_unverified','true');
  const res=await authFetch('/api/v1/actions/bus-address?'+q,{method:'POST'});
  if(!res.ok){
    // No answer does not mean not received: after a change the inverter may have moved.
    if(res.networkError)return lost(res.why);
    const d=await res.json().catch(()=>({}));
    return back((d.error&&d.error.message)||httpWhy(res));
  }
  const started=Date.now();
  while(Date.now()-started<180000){
    await new Promise(f=>setTimeout(f,1000));
    let d;try{d=await getJson('/api/v1/bus-address')}catch(e){continue}
    if(d.status==='requested')continue;
    // Idle: the bridge restarted. Something else's result: another page used the bus.
    if(d.status!=='done'||d.action!==action||d.profile!==r.map||d.from!==r.from||
       (action!=='identify'&&(d.to!==r.to||d.expected_serial!==r.serial)))break;
    return baResult(r,action,d);
  }
  lost('The bridge did not report a result: it restarted, or another page used the bus.');
}
function baResult(r,action,d){
  if(action==='identify'){
    if(d.result!=='identified')return baStep(r,'look',BA_WHY[d.result]||'The bridge answered: '+d.result);
    if(r.done.some(x=>x.serial===d.serial))return baStep(r,'look','This is '+d.serial+', which you already set up. Connect the next one.');
    r.serial=d.serial;r.to=baFree();
    return baStep(r,'found');
  }
  if(d.result==='moved')return baSave(r);
  if(action==='change'&&!d.written)
    return baStep(r,d.result==='target_in_use'||d.result==='refused'?'found':'look',BA_WHY[d.result]||'Nothing was written: '+d.result);
  baStep(r,'stuck',BA_STUCK[d.result]||BA_WHY[d.result]||'The bridge answered: '+d.result);
}
async function baSave(r){
  r.doing='save';baStep(r,'busy');
  if(!await freshRows())return baStep(r,'unsaved',ROWS_UNREAD);
  // Already there: an earlier try was stored, and only its answer got lost.
  if(!baRowAt(r.to,r.map)){
    const {body,problem}=baBody(r);
    if(problem)return baStep(r,'unsaved',problem);
    const p=await patch(body);
    if(!p.ok)return baStep(r,'unsaved',p.why);
  }
  r.done.push({serial:r.serial,to:r.to});
  baStep(r,'saved');
  invNextMs=0;loadInverters(true);
}

// ---------------- raw bus capture ----------------
let capTimer=null, capture=null;
function captureHtml(){
  return `<div style="margin-top:12px">
    <div class="hint"><b>Polling stops for the whole recording</b>, and the bridge stays silent throughout: it only listens. Make the other end talk while it runs — start the vendor app, plug in the monitoring dongle, or wait for its own poll cycle.</div>
    <label for="cap_baud">Listen at</label>
    <select id="cap_baud" class="sh">${[9600,19200,38400,57600,115200].map(b=>`<option ${b===9600?'selected':''}>${b}</option>`).join('')}</select>
    <div class="hint">The baud rate is part of what you do not know yet. Guess, look at the result, try another: a <b>wrong</b> rate gives plenty of bytes and <b>no valid checksums</b>, which is exactly how you tell. 9600 first — it is by far the most common.</div>
    <label for="cap_par">Parity</label>
    <select id="cap_par" class="sh">${['none','even','odd'].map(p=>`<option>${p}</option>`).join('')}</select>
    <label for="cap_secs">Record for (seconds)</label>
    <input id="cap_secs" class="sh" type="number" value="30" min="1" max="300">
    <div class="acts"><button onclick="startCapture()">Start recording</button></div>
    <div id="cap_msg" class="msg hide"></div><div id="cap_out"></div></div>`;
}
async function startCapture(){
  const q='?seconds='+(Number(val('cap_secs'))||30)+'&baud='+val('cap_baud')+'&parity='+val('cap_par');
  say('#cap_msg','','Starting…');$('#cap_out').innerHTML='';
  const r=await authFetch('/api/v1/actions/capture'+q,{method:'POST'});
  if(!r.ok&&r.status!==202){
    const d=await r.json().catch(()=>({}));
    say('#cap_msg','err',esc((d.error&&d.error.message)||httpWhy(r)));return;
  }
  say('#cap_msg','','Recording… make the other device talk now.');
  if(capTimer)clearInterval(capTimer);
  const me=capTimer=setInterval(guarded(()=>pollCapture(me)),1000);
}
async function pollCapture(me){
  // The panel can be replaced while a capture runs. Stop rather than throw on a null every
  // second for the rest of the session -- the report is still there to fetch.
  if(capTimer!==me){clearInterval(me);return}
  if(!$('#cap_msg')){clearInterval(capTimer);capTimer=null;return}
  let d;try{d=await getJson('/api/v1/capture')}catch(e){return}
  if(capTimer!==me){clearInterval(me);return}  // a newer capture started meanwhile (see guarded)
  if(d.status==='requested'||d.status==='running'){
    say('#cap_msg','','Recording… '+Math.round((d.elapsed_ms||0)/1000)+' of '+(d.requested_seconds||0)+
      ' s — '+(d.summary?d.summary.bytes:0)+' bytes so far.');
    return;
  }
  clearInterval(capTimer);capTimer=null;
  if(d.status==='failed'){say('#cap_msg','err','Could not record: '+esc(d.error||'unknown'));return}
  if(d.status==='idle')return;
  renderCapture(d);
}
function renderCapture(d){
  capture=d;
  const s=d.summary||{}, ok=(s.modbus_crc_ok||0)+(s.aa55_frames_ok||0);
  // The verdict, stated rather than left to be inferred from a table of hex. Bytes with no valid
  // checksum is a wrong baud rate, which is a different problem from a silent bus.
  if(!s.bytes)say('#cap_msg','err','Nothing at all on the line at '+esc(d.line.baud_rate)+
    ' baud. Either the device said nothing while this ran, or the wiring is wrong (A/B swapped is the usual one).');
  else if(!ok)say('#cap_msg','err',esc(s.bytes)+' bytes, but not one valid checksum. That is what a wrong baud rate looks like — try another from the list. It can also mean a protocol that is neither Modbus RTU nor AA55, which the hex below is still worth keeping.');
  else say('#cap_msg','ok',esc(s.frames)+' frames, '+esc(s.bytes)+' bytes, '+esc(ok)+
    ' with a valid checksum at '+esc(d.line.baud_rate)+' baud. That is the right line speed.');
  $('#cap_out').innerHTML=`
    ${s.truncated?'<div class="msg err" style="display:block">Stopped early — the frame limit was reached. The beginning is kept, which is the part a handshake needs.</div>':''}
    <table><thead><tr><th scope="col" class="n">Time</th><th scope="col" class="n">Gap</th><th scope="col" class="n">Len</th><th scope="col">Checksum</th><th scope="col">Bytes</th></tr></thead><tbody>
      ${(d.frames||[]).map(f=>`<tr><td class="n">${esc(f.offset_ms)} ms</td><td class="n dim">${esc(f.gap_before_ms)} ms</td>
        <td class="n">${esc(f.length)}</td>
        <td>${f.modbus_crc_ok?'<span style="color:var(--ok)">Modbus</span>':f.aa55_ok?'<span style="color:var(--ok)">AA55</span>':'<span class="dim">—</span>'}</td>
        <td><code style="word-break:break-all">${esc(f.hex)}</code></td></tr>`).join('')}
    </tbody></table>
    <div class="acts"><button onclick="downloadCapture()">Download as a text file</button></div>
    <div class="hint">Attach it to an issue. Note what the device is and what was talking to it while this ran — that context is the part nobody can recover from the bytes.</div>`;
}
function downloadCapture(){
  const d=capture;if(!d)return;
  const s=d.summary||{};
  const lines=['# Heliograph raw RS485 capture',
    '# line: '+d.line.baud_rate+' baud, '+d.line.parity+' parity, '+d.line.data_bits+' data bits, '+d.line.stop_bits+' stop bits',
    '# frame boundaries cut on '+d.line.idle_gap_ms+' ms of silence',
    '# '+s.frames+' frames, '+s.bytes+' bytes, '+(s.modbus_crc_ok||0)+' valid Modbus CRC, '+
      (s.aa55_frames_ok||0)+' valid AA55'+(s.truncated?' (stopped at the frame limit)':''),
    '#','# time_ms  gap_ms  len  checksum  bytes',
    ...(d.frames||[]).map(f=>String(f.offset_ms).padStart(8)+'  '+String(f.gap_before_ms).padStart(6)+'  '+
      String(f.length).padStart(3)+'  '+(f.modbus_crc_ok?'modbus  ':f.aa55_ok?'aa55    ':'-       ')+'  '+f.hex)];
  saveBlob(new Blob([lines.join('\n')+'\n'],{type:'text/plain'}),'heliograph-capture-'+d.line.baud_rate+'.txt');
}
// ---------------- register reader ----------------
// For working out a register map without a rebuild per guess: ask, see the raw words. Reads
// only -- the bridge sends 0x03/0x04 and nothing else -- so it is safe on a register nobody has
// identified yet. Kept in a variable like the driver capture, so a repaint keeps the answer.
let regTimer=null, regRead=null;
function regReadHtml(){
  return `<div class="card" style="margin-top:12px">
    <div class="between"><h3>Read registers</h3>
      <button class="alt pill" onclick="startRegRead()">Read</button></div>
    <div class="hint"><b>Read-only.</b> One read takes the place of one poll, on the line settings the bridge is already using. Every view of the raw words is shown, because signedness, scale and word order are usually what you are trying to find out.</div>
    <div style="display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-top:12px">
      <label for="rr_unit" style="margin:0">Unit</label>
      <input id="rr_unit" class="tiny" type="number" value="1" min="1" max="247" style="width:64px">
      <select id="rr_space" class="tiny" aria-label="Register space"><option value="holding">holding (03), read and write</option><option value="input">input (04), read only</option></select>
      <label for="rr_addr" style="margin:0">Register</label>
      <input id="rr_addr" class="tiny" type="number" min="0" max="65535" style="width:96px">
      <label for="rr_count" style="margin:0">Count</label>
      <input id="rr_count" class="tiny" type="number" value="2" min="1" max="16" style="width:64px">
    </div>
    <div id="rr_msg" class="msg hide"></div><div id="rr_out"></div></div>`;
}
async function startRegRead(){
  const addr=val('rr_addr').trim();
  if(addr===''){say('#rr_msg','err','Enter a register number.');return}
  const q='?unit='+encodeURIComponent(val('rr_unit'))+'&space='+encodeURIComponent(val('rr_space'))+
    '&address='+encodeURIComponent(addr)+'&count='+encodeURIComponent(val('rr_count'));
  say('#rr_msg','','Reading…');$('#rr_out').innerHTML='';regRead=null;
  const r=await authFetch('/api/v1/actions/read-registers'+q,{method:'POST'});
  if(!r.ok&&r.status!==202){
    const d=await r.json().catch(()=>({}));
    say('#rr_msg','err',esc((d.error&&d.error.message)||httpWhy(r)));return;
  }
  if(regTimer)clearInterval(regTimer);
  const started=Date.now();
  // Keeps polling when the tab is left, so the answer is there on return. The read goes out in
  // a poll slot of the RS485 task, so it can take a while: say so instead of calling it lost.
  const me=regTimer=setInterval(guarded(async()=>{
    const waited=Date.now()-started;
    if(regTimer!==me){clearInterval(me);return}
    if(waited>180000){clearInterval(regTimer);regTimer=null;say('#rr_msg','err','No answer from the bridge in 3 minutes.');return}
    let d;try{d=await getJson('/api/v1/registers')}catch(e){return}
    if(regTimer!==me){clearInterval(me);return}  // a newer read started meanwhile (see guarded)
    if(d.status!=='done'){if(waited>5000)say('#rr_msg','','Queued — the bus is busy with something else, the read goes out after it.');return}
    clearInterval(regTimer);regTimer=null;renderRegRead(d);
  }),1000);
}
const REG_RESULT={timeout:'Nothing answered. Check the unit id, and that this register space exists on the device.',
  exception:'The device answered and refused',crc:'Bytes arrived with a bad checksum — a wiring or line-speed problem, not the register.',
  protocol:'An answer came back, but not to this question (wrong unit or a malformed frame).',
  transport_error:'The bridge could not send on the bus.'};
function renderRegRead(d){
  regRead=d;
  if(!$('#rr_out'))return;
  const where=`unit ${esc(d.unit)}, ${esc(d.space)} ${esc(d.address)}`+(d.count>1?`–${esc(d.address+d.count-1)}`:'');
  if(d.result!=='ok'){
    const why=REG_RESULT[d.result]||esc(d.result);
    say('#rr_msg','err',`${where}: ${why}${d.result==='exception'?` (exception ${esc(d.exception_code)}${d.exception_code===2?', illegal data address: the device has no such register':''})`:''}`);
    return;
  }
  say('#rr_msg','ok',where);
  const v=d.values||[], s16=x=>x>=32768?x-65536:x, s32=x=>x>=2147483648?x-4294967296:x;
  const rows=v.map((x,i)=>{
    const nx=v[i+1], hi=nx===undefined?null:x*65536+nx, lo=nx===undefined?null:nx*65536+x;
    return `<tr><td>${esc(d.address+i)}</td><td><code>0x${x.toString(16).toUpperCase().padStart(4,'0')}</code></td>
      <td>${esc(x)}</td><td>${esc(s16(x))}</td>
      <td>${hi===null?'—':esc(hi)+' / '+esc(s32(hi))}</td><td>${lo===null?'—':esc(lo)+' / '+esc(s32(lo))}</td></tr>`;
  }).join('');
  $('#rr_out').innerHTML=`<div style="overflow-x:auto"><table style="margin-top:12px"><tr><th scope="col">Register</th><th scope="col">Hex</th><th scope="col">Unsigned<br><span class="dim">u16</span></th><th scope="col">Signed<br><span class="dim">s16</span></th>
    <th scope="col">32-bit, this word high<br><span class="dim">unsigned / signed</span></th><th scope="col">32-bit, this word low<br><span class="dim">unsigned / signed</span></th></tr>${rows}</table></div>
    <div class="hint">Raw words, before any scale. A 32-bit value spans this register and the next.</div>`;
}

// ---------------- driver capture: recording the conversation we already have ----------------
// Lives on Health, not in the troubleshooting flow. That flow only appears when discovery names
// nothing, which is exactly the bridge this cannot help -- there is no driver talking to record.
let dcapTimer=null, driverCapture=null;
function driverCaptureHtml(){
  return `<div class="card" style="margin-top:12px">
    <div class="between"><h3>Record the driver's own conversation</h3>
      <button class="alt pill" onclick="startDriverCapture()">Start recording</button></div>
    <div class="hint"><b>Polling continues</b> — that traffic is the recording. Nothing is
      interrupted and the inverter keeps reporting throughout. Use this to check what the bridge
      actually puts on the wire against the protocol document, or to attach real bytes to a bug
      report when you have no RS485 tap at the inverter.</div>
    <div style="display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-top:12px">
      <label for="dcap_secs" style="margin:0">Record for</label>
      <input id="dcap_secs" class="tiny" type="number" value="30" min="1" max="300" style="width:80px">
      <span class="hint" style="margin:0">seconds — a poll cycle or two is usually enough</span>
    </div>
    <div id="dcap_msg" class="msg hide"></div><div id="dcap_out"></div></div>`;
}
async function startDriverCapture(){
  // No line settings: there is a working driver, so the bridge knows the line and the API
  // refuses the parameters rather than recording at something other than what you asked for.
  const q='?mode=driver&seconds='+(Number(val('dcap_secs'))||30);
  say('#dcap_msg','','Starting…');$('#dcap_out').innerHTML='';driverCapture=null;
  const r=await authFetch('/api/v1/actions/capture'+q,{method:'POST'});
  if(!r.ok&&r.status!==202){
    const d=await r.json().catch(()=>({}));
    say('#dcap_msg','err',esc((d.error&&d.error.message)||httpWhy(r)));return;
  }
  say('#dcap_msg','','Recording while the bridge polls…');
  if(dcapTimer)clearInterval(dcapTimer);
  const me=dcapTimer=setInterval(guarded(()=>pollDriverCapture(me)),1000);
}
async function pollDriverCapture(me){
  if(dcapTimer!==me){clearInterval(me);return}
  if(!$('#dcap_msg')){clearInterval(dcapTimer);dcapTimer=null;return}
  let d;try{d=await getJson('/api/v1/capture/driver')}catch(e){return}
  if(dcapTimer!==me){clearInterval(me);return}  // a newer capture started meanwhile (see guarded)
  if(d.status==='requested'||d.status==='running'){
    // No byte count while it runs: the frames belong to the bus task until it is done, and
    // "0 bytes so far" would read as a silent bus.
    say('#dcap_msg','','Recording… '+Math.round((d.elapsed_ms||0)/1000)+' of '+(d.requested_seconds||0)+' s.');
    return;
  }
  clearInterval(dcapTimer);dcapTimer=null;
  if(d.status==='idle')return;
  renderDriverCapture(d);
}
function renderDriverCapture(d){
  driverCapture=d;
  const s=d.summary||{}, sent=s.sent||0, got=s.received||0;
  // The verdict first. Unlike the passive mode (is the line speed right?), the line is known
  // here, so the question is whether anything answered.
  if(!sent)say('#dcap_msg','err','The bridge sent nothing at all during the recording. Either no device is configured, or the poll interval is longer than the window — try a longer recording.');
  else if(!got)say('#dcap_msg','err',esc(sent)+' requests went out and nothing came back. The bridge is talking and the device is not answering: check the address, the wiring, and whether the inverter is awake.');
  else say('#dcap_msg','ok',esc(sent)+' requests, '+esc(got)+' replies, '+esc(s.bytes)+' bytes at '+esc(d.line.baud_rate)+' baud.');
  $('#dcap_out').innerHTML=`
    ${s.truncated?'<div class="msg err" style="display:block">Stopped early — a limit was reached. The beginning is kept.</div>':''}
    <table><thead><tr><th scope="col" class="n">Time</th><th scope="col"><span class="sr">Direction</span></th><th scope="col" class="n">Gap</th><th scope="col" class="n">Len</th><th scope="col">Checksum</th><th scope="col">Cut by</th><th scope="col">Bytes</th></tr></thead><tbody>
      ${(d.frames||[]).map(f=>`<tr><td class="n">${esc(f.offset_ms)} ms</td>
        <td>${f.direction==='tx'?'<b><span aria-hidden="true">→</span><span class="sr">bridge asked</span></b>':'<span style="color:var(--ok)"><span aria-hidden="true">←</span><span class="sr">device answered</span></span>'}</td>
        <td class="n dim">${esc(f.gap_before_ms)} ms</td>
        <td class="n">${esc(f.length)}</td>
        <td>${f.modbus_crc_ok?'<span style="color:var(--ok)">Modbus</span>':f.aa55_ok?'<span style="color:var(--ok)">AA55</span>':'<span class="dim">—</span>'}</td>
        <td class="dim">${esc(f.cut_by==='byte_cap'?'split':f.cut_by==='capture_full'?'full':f.cut_by==='direction_change'?'turn':f.cut_by==='idle_gap'?'silence':'end')}</td>
        <td><code style="word-break:break-all">${esc(f.hex)}</code></td></tr>`).join('')}
    </tbody></table>
    <div class="hint"><b aria-hidden="true">→</b><span class="sr">An arrow to the right</span> is the bridge asking, <b aria-hidden="true">←</b><span class="sr">an arrow to the left</span> is the device answering. The gap on a
      reply is how long that device took — which is what a driver's read timeout has to cover.
      <b>split</b> in the last column means the record hit its byte limit, so those bytes and the
      next row's may belong to one frame; <b>full</b> means the recording ran out of room there
      and nothing after it was kept.</div>
    <div class="acts"><button onclick="downloadDriverCapture()">Download as a text file</button></div>`;
}
function downloadDriverCapture(){
  const d=driverCapture;if(!d)return;
  const s=d.summary||{};
  const lines=['# Heliograph driver capture (the bridge kept polling throughout)',
    '# line: '+d.line.baud_rate+' baud, '+d.line.parity+' parity, '+d.line.data_bits+' data bits, '+d.line.stop_bits+' stop bits',
    '# '+s.frames+' records, '+s.bytes+' bytes, '+(s.sent||0)+' sent, '+(s.received||0)+' received, '+
      (s.modbus_crc_ok||0)+' valid Modbus CRC, '+(s.aa55_frames_ok||0)+' valid AA55'+
      (s.truncated?' (stopped at a limit)':''),
    '#','# dir  time_ms  gap_ms  len  checksum  cut_by            bytes',
    ...(d.frames||[]).map(f=>(f.direction==='tx'?'-> ':'<- ')+String(f.offset_ms).padStart(8)+'  '+
      String(f.gap_before_ms).padStart(6)+'  '+String(f.length).padStart(3)+'  '+
      (f.modbus_crc_ok?'modbus  ':f.aa55_ok?'aa55    ':'-       ')+'  '+String(f.cut_by).padEnd(16)+'  '+f.hex)];
  saveBlob(new Blob([lines.join('\n')+'\n'],{type:'text/plain'}),'heliograph-driver-capture.txt');
}
function saveBlob(blob,name){
  const url=URL.createObjectURL(blob);
  const a=document.createElement('a');a.href=url;a.download=name;
  // In the DOM before the click: Firefox ignores a synthetic click on a detached anchor, so a
  // download that works in Chrome does nothing at all there, silently.
  document.body.appendChild(a);a.click();a.remove();
  // Revoked on the next tick: Safari has not started the download when click() returns.
  setTimeout(()=>URL.revokeObjectURL(url),1000);
}

// ---------------- backup and restore ----------------
// Nothing is staged on the bridge between preview and apply, which is why applying re-sends the
// file rather than confirming a token: there is no server-side session to expire, to be raced
// by a second tab, or to apply something other than what was on screen.
let rsPending=null;
async function downloadBackup(){
  const withSecrets=chk('bk_sec');
  say('#bk_msg','','Preparing…');
  const r=await authFetch('/api/v1/config/backup'+(withSecrets?'?secrets=true':''));
  if(!r.ok){say('#bk_msg','err','Could not export: '+esc(httpWhy(r)));return}
  const text=await r.text();
  let name='heliograph-backup.json';
  const cd=(r.headers.get&&r.headers.get('Content-Disposition'))||'';
  const m=cd.match(/filename="([^"]+)"/);
  if(m)name=m[1];
  saveBlob(new Blob([text],{type:'application/json'}),name);
  say('#bk_msg','ok','Downloaded '+esc(name)+(withSecrets?' — it contains passwords in plain text.':' — no passwords in it.'));
}
async function previewRestore(){
  $('#rs_pv').innerHTML='';
  const f=$('#rs_file').files[0];
  if(!f){say('#rs_msg','err','Choose a backup file first.');return}
  let text;try{text=await f.text()}catch(e){say('#rs_msg','err','Could not read that file: '+esc(e.message));return}
  say('#rs_msg','','Checking the file…');
  const r=await authFetch('/api/v1/config/restore?dry_run=true',
    {method:'POST',headers:{'Content-Type':'application/json'},body:text});
  const d=await r.json().catch(()=>({}));
  if(!r.ok){say('#rs_msg','err',esc((d.error&&d.error.message)||httpWhy(r)));return}
  rsPending=text;
  $('#rs_msg').classList.add('hide');
  const b=d.backup||{};
  const src=[b.firmware_version?'written by firmware '+esc(b.firmware_version):'',
    b.exported_at?'on '+esc(String(b.exported_at).replace('T',' ').replace('Z',' UTC')):'',
    b.includes_secrets?'<b>contains passwords</b>':'contains no passwords'].filter(Boolean).join(' · ');
  if(!d.change_count){
    $('#rs_pv').innerHTML=`<div class="msg ok" style="display:block">This backup matches the bridge's current configuration exactly — nothing would change.<div class="hint">${src}</div></div>`;
    return;
  }
  $('#rs_pv').innerHTML=`<div class="hint">${src}</div>
    <table><thead><tr><th scope="col">Setting</th><th scope="col">Now</th><th scope="col">After restore</th></tr></thead><tbody>
    ${(d.changes||[]).map(c=>`<tr><th scope="row">${esc(c.field)}</th><td class="dim">${esc(c.before)}</td><td><b>${esc(c.after)}</b></td></tr>`).join('')}
    </tbody></table>
    <div class="hint">${esc(d.change_count)} setting(s) would change.${
      d.reboot_required?' The bridge <b>restarts</b> afterwards — some of these only take effect at boot.':''}${
      d.rollback_exists?' You already have an undo point from an earlier restore; this <b>replaces</b> it, so undoing afterwards comes back to the configuration the bridge has right now. If the flash has no room for the new one, there will be no way back to the configuration the bridge has right now.':''}</div>
    <div class="acts"><button onclick="applyRestore()">Apply these ${esc(d.change_count)} change(s)</button></div>`;
}
async function applyRestore(){
  if(rsPending===null){say('#rs_msg','err','Preview the file again before applying.');return}
  $('#rs_pv').innerHTML='';
  say('#rs_msg','','Applying…');
  const r=await authFetch('/api/v1/config/restore',
    {method:'POST',headers:{'Content-Type':'application/json'},body:rsPending});
  const d=await r.json().catch(()=>({}));
  if(!r.ok){say('#rs_msg','err',esc((d.error&&d.error.message)||httpWhy(r)));return}
  rsPending=null;
  say('#rs_msg','ok','Restored '+esc(d.changed_fields||0)+' setting(s).'+
    (d.reboot_required?(restarting=Date.now(),' The bridge is restarting — this page reloads by itself when it is back.'):' No restart needed.')+
    (d.rollback_stored?' To go back, press “Undo the last restore” in the Backup card.':' No undo point was stored for this restore, so “Undo the last restore” cannot bring back the configuration from just before it. Usually that means the flash had no room for a second copy.'));
}
// The bridge swaps the undo point with the running configuration, so this button toggles
// between two configurations, and which one a press leads to depends on what happened before:
// one undo, two, or a restore whose own undo copy did not fit. Rather than describe that, the
// page asks the bridge where this press would go and puts the answer in the question.
const UNDO_PREVIEW_ROWS=12;
async function undoRestore(){
  say('#bk_msg','','Checking the undo point…');
  const p=await authFetch('/api/v1/actions/undo-restore?dry_run=true',{method:'POST'});
  const pv=await p.json().catch(()=>({}));
  let what;
  if(p.ok){
    // A bridge that does not know the preview would have swapped on that request. Seen from
    // here that is an answer without the field every preview carries, and the one thing not
    // to do is ask a question and send a second swap after it.
    if(typeof pv.same_as_running!=='boolean'){
      say('#bk_msg','err','The bridge gave no preview. Reload this page before pressing this again.');
      return;
    }
    // Not a question worth asking: the swap would write the same configuration back.
    if(pv.same_as_running){
      say('#bk_msg','ok','The undo point holds the configuration the bridge is already running, so there is nothing to switch to.');
      return;
    }
    // A native dialog has no table and, on a phone, little room: a value is cut where the
    // restore preview would wrap it.
    const cut=v=>{v=String(v);return v.length>60?v.slice(0,57)+'…':v};
    const rows=(pv.changes||[]).slice(0,UNDO_PREVIEW_ROWS).map(c=>c.field+': '+cut(c.before)+' → '+cut(c.after));
    const more=(pv.change_count||0)-rows.length;
    // No rows while the undo point is not what runs: the same settings, stored differently.
    // A password that changes is a row of its own, as "(set)" becoming "(set, but different)".
    what=(rows.length
        ?'This changes '+pv.change_count+' setting(s):\n\n'+rows.join('\n')+(more>0?'\n…and '+more+' more':'')
        :'No setting differs.')+
      (pv.reboot_required?'\n\nThe bridge restarts afterwards.':'');
  }else if(p.status>=500){
    // Undo is what someone reaches for after a restore went wrong, and a bridge short of memory
    // is when the preview fails. It must not take the way back with it.
    what='The bridge could not show what would change ('+((pv.error&&pv.error.message)||httpWhy(p))+').';
  }else{
    say('#bk_msg','err',esc((pv.error&&pv.error.message)||httpWhy(p)));
    return;
  }
  if(!confirm('Switch to the configuration in the undo point?\n\n'+what+
      '\n\nPressing this button again switches back.')){
    const m=$('#bk_msg');if(m)m.classList.add('hide');
    return;
  }
  say('#bk_msg','','Switching…');
  const r=await authFetch('/api/v1/actions/undo-restore',{method:'POST'});
  const d=await r.json().catch(()=>({}));
  if(!r.ok){say('#bk_msg','err',esc((d.error&&d.error.message)||httpWhy(r)));return}
  say('#bk_msg','ok','Switched.'+(d.rebooting?(restarting=Date.now(),' The bridge is restarting — this page reloads by itself when it is back.'):' No restart needed.')+
    ' Pressing this again switches back.');
}

// ---------------- firmware update ----------------
// The check runs HERE, in your browser, never on the bridge -- which is what keeps "works with
// no internet at all" true for the device. The feed comes from GitHub Pages rather than the
// release assets, because release downloads redirect to a host that sends no CORS headers.
const UPDATE_FEED='https://timdebruijn.github.io/heliograph/';
let updLatest=null;
async function updatesEnabled(){
  if(window.__updEnabled!==undefined)return window.__updEnabled;
  try{const c=cfg||await getJson('/api/v1/config');window.__updEnabled=!(c.updates&&c.updates.check_enabled===false)}
  catch(e){window.__updEnabled=false}
  return window.__updEnabled;
}
// Not a string compare, and that is the whole point: "0.9.0" sorts ABOVE "0.14.0" as text, so a
// naive version nags forever about a downgrade. Checked by tools/check_web_js.py in node.
function semver(text){
  const m=/^\s*v?(\d{1,5})\.(\d{1,5})\.(\d{1,5})(?!\d|\.\d)/.exec(String(text||''));
  return m?[+m[1],+m[2],+m[3]]:null;
}
function isNewer(current,candidate){
  const a=semver(current), b=semver(candidate);
  if(!a||!b)return false;
  for(let i=0;i<3;i++){if(b[i]!==a[i])return b[i]>a[i]}
  return false;
}
/// Silent on every failure: no internet, a captive portal, a blocked domain and a rewritten feed
/// all mean "say nothing", never an error on a page whose job is showing solar production.
async function checkForUpdate(manual){
  if(!S||!S.bridge)return null;
  try{
    const r=await fetch(UPDATE_FEED+'latest.json',{cache:'no-store'});
    if(!r.ok)throw new Error('HTTP '+r.status);
    const d=await r.json();
    if(!semver(d.version))throw new Error('unrecognised feed');
    updLatest=d;
  }catch(e){updLatest=null;return manual?{error:e.message}:null}
  const newer=isNewer(S.bridge.firmware_version,updLatest.version);
  const badge=$('#updbadge');
  if(badge)badge.classList.toggle('hide',!newer);
  return {newer,latest:updLatest.version};
}
async function gotoUpdate(){
  goTab('bridge');
  const c=$('#updcard');
  if(c)window.scrollTo({top:Math.max(0,c.getBoundingClientRect().top+window.scrollY-80),behavior:'smooth'});
}
function updRender(){
  const box=$('#updbox');if(!box)return;
  const cur=(S&&S.bridge&&S.bridge.firmware_version)||'unknown';
  if(!updLatest){
    box.innerHTML=`<div class="hint">Running <b>${esc(cur)}</b>. No release information — either the check is off, or this browser could not reach github.io.</div>`;
    return;
  }
  const board=(S&&S.bridge&&S.bridge.board_id)||'';
  const asset=(updLatest.boards||{})[board];
  if(!isNewer(cur,updLatest.version)){
    box.innerHTML=`<div class="hint">Running <b>${esc(cur)}</b>, which is the latest release (<b>${esc(updLatest.version)}</b>).</div>`;
    return;
  }
  if(!asset){
    // A release carrying no image for this board says so, rather than offering a button that
    // would hand the bridge somebody else's firmware.
    box.innerHTML=`<div class="msg err" style="display:block">Release <b>${esc(updLatest.version)}</b> is available but carries no image for this board (<code>${esc(board||'unknown')}</code>). Nothing to install from here.</div>`;
    return;
  }
  box.innerHTML=`<div class="msg ok" style="display:block"><b>${esc(updLatest.version)}</b> is available. You are running ${esc(cur)}.
      ${safeUrl(updLatest.notes_url)?`<a href="${esc(safeUrl(updLatest.notes_url))}" target="_blank" rel="noopener noreferrer">Release notes<span class="sr"> (opens in a new tab)</span></a>`:''}</div>
    <div class="hint">${Math.round((asset.size||0)/1024)} kB. Your browser downloads it and hands it to the bridge, which checks it against the checksum from the release before writing anything. That proves the image arrived intact — it is not a signature, and does not prove who built it.</div>
    <div class="acts"><button id="upd_btn" onclick="installUpdate()">Install ${esc(updLatest.version)}</button></div>
    <div id="upd_prog" class="prog" role="progressbar" aria-label="Firmware upload" aria-valuemin="0" aria-valuemax="100" aria-valuenow="0"><div></div></div>
    <div id="upd_msg" class="msg hide"></div>`;
}
async function manualCheck(){
  const box=$('#updbox');
  if(box)box.innerHTML='<div class="hint">Checking…</div>';
  const r=await checkForUpdate(true);
  if(r&&r.error){
    box.innerHTML=`<div class="msg err" style="display:block">Could not reach the release feed: ${esc(r.error)}. This browser needs internet access for the check; the bridge itself never makes this request.</div>`;
    return;
  }
  updRender();
}
// XMLHttpRequest, not fetch: fetch cannot report UPLOAD progress, and a minute of silent
// "uploading…" reads as a hang.
// True only while bytes are on their way or the bridge is writing them: what a restart would cut.
// A flag, not the button's disabled state -- the button also stays disabled after a finished
// upload, and a repaint of its card re-enables it mid-upload.
let uploading=false;
function upload(url,blob,filename,btnSel,progSel,msgSel,done){
  const btn=$(btnSel), pb=$(progSel), pf=pb&&pb.firstElementChild;
  let nextSaid=25, sent=false;
  const send=mayRetry=>{
    sent=false;  // per attempt: a 401 retry must not inherit the first attempt's 100 %
    const x=new XMLHttpRequest();
    x.open('POST',url);
    // Generous: the upload, then the checksum and the flash write, over a LAN. Without a timeout
    // a hung socket leaves the button disabled and the bar up for good.
    x.timeout=300000;
    x.setRequestHeader('Authorization','Basic '+sessionStorage.getItem('hg_auth'));
    x.upload.onprogress=e=>{
      if(!e.lengthComputable)return;
      const p=Math.round(e.loaded/e.total*100);
      if(pf)pf.style.width=p+'%';
      if(pb)pb.setAttribute('aria-valuenow',p);
      // say() keeps progress quiet; a quarter at a time is enough to know it is moving.
      // At 100 % the wait that follows is the flash write, so that is what gets said.
      if(e.loaded>=e.total)sent=true;  // the last byte, not a percentage that rounds to 100
      if(p>=nextSaid){announce(p<100?p+'%':'Upload complete, verifying and writing flash.');nextSaid=Math.floor(p/25)*25+25}
      say(msgSel,'',p<100?'Uploading to the bridge… '+p+'%':'Upload complete — verifying the checksum and writing flash…');
    };
    x.onload=()=>{
      uploading=false;
      if(x.status===401&&mayRetry){
        clearAuth();
        askAuth(true).then(ok=>{if(ok)send(false);else{if(btn)btn.disabled=false;say(msgSel,'err','Sign-in cancelled. Nothing was changed.')}});
        return;
      }
      let d={};try{d=JSON.parse(x.responseText)}catch(e){}
      if(pb)pb.style.display='none';
      if(x.status<200||x.status>=300){
        if(btn)btn.disabled=false;
        say(msgSel,'err','Refused: '+esc((d.error&&d.error.message)||('HTTP '+x.status))+' — the running firmware is untouched.');
        return;
      }
      // The bridge restarts into the image it just took. Asked for, so the page reloads when it is
      // back even with this panel open -- also when the image carries the same version.
      restarting=Date.now();
      say(msgSel,'ok',done);
    };
    // Lost connection. Before the last byte the bridge aborts the half-written image, so nothing
    // changed. AFTER it, the bridge may have verified the image, switched partitions and
    // restarted before its answer got out -- this page cannot know, so it must not claim either.
    x.onerror=x.ontimeout=()=>{uploading=false;if(pb)pb.style.display='none';if(btn)btn.disabled=false;
      if(sent)restarting=Date.now();
      say(msgSel,'err',sent
        ?'The connection dropped after the upload finished. The bridge may be restarting into the new firmware: if it does, this page reloads by itself when it is back — check the version then.'
        :'Upload failed: the connection dropped before it finished — nothing was installed, the running firmware is untouched.')};
    say(msgSel,'','Uploading to the bridge… 0%');
    announce('Uploading to the bridge.');nextSaid=25;
    if(pb){pb.style.display='block';pf.style.width='0%';pb.setAttribute('aria-valuenow',0)}
    if(btn)btn.disabled=true;
    // FormData: the browser sets the multipart boundary itself; setting Content-Type by hand
    // here breaks the upload.
    const fd=new FormData();fd.append('firmware',blob,filename);
    uploading=true;
    x.send(fd);
  };
  send(true);
}
// Prove the password BEFORE any work: the OTA POST is the first request that checks it, so a
// typo would otherwise cost the whole image download and upload before the bridge says 401.
// /logs is a cheap admin-gated GET behind the same check as /ota; authFetch() re-asks on a
// wrong password, as everywhere else. Times out after 10 s and never throws: both callers
// re-enable their button on false.
async function adminProven(msgSel){
  const r=await authFetch('/api/v1/logs?limit=1',{timeoutMs:10000});
  if(r.ok)return true;
  if(r.networkError){say(msgSel,'err','Could not reach the bridge — nothing was sent.');return false}
  const d=await r.json().catch(()=>({}));
  const why=r.cancelled?'Sign-in cancelled':r.status===401&&!(d.error&&d.error.message)?'Wrong password':
    esc((d.error&&d.error.message)||httpWhy(r)).replace(/\.$/,'');
  say(msgSel,'err',why+' — nothing was sent.');
  return false;
}
// The board an image's file name says it is for. Release images are named
// heliograph-<version>-<board>.bin (heliograph-<board>.bin on the flasher site); 'factory' is the
// USB flasher's full image, which carries a bootloader and a partition table and is no OTA image.
// null when the name says nothing -- a renamed or self-built file. The board list is release.yml's
// BOARDS; nothing in the image itself says which board it was built for (see the OTA handler).
const BOARD_IDS=['rs485-can','relay-1ch','relay-6ch'];
function imageBoard(name){
  const n=String(name||'').toLowerCase();
  if(/-factory\.bin$/.test(n))return 'factory';
  return BOARD_IDS.find(b=>n.endsWith('-'+b+'.bin'))||null;
}
async function otaUpload(){
  const f=$('#ota_file').files[0];
  if(!f){say('#ota_msg','err','Choose a firmware .bin first.');return}
  // An image for another board boots happily on the wrong pins, and the rollback does not catch
  // it because the bridge looks healthy. The name is all there is to go on, so it is read: a
  // mismatch is refused here, and a named board travels as ?board= so the bridge checks too.
  const board=(S&&S.bridge&&S.bridge.board_id)||'', named=imageBoard(f.name);
  if(named==='factory'){say('#ota_msg','err','That is the full factory image, for the USB flasher. Over the air this bridge takes the image without “-factory” in its name.');return}
  if(named&&board&&named!==board){say('#ota_msg','err','That file is named for the '+esc(named)+' board, and this bridge is the '+esc(board)+' board. Use heliograph-…-'+esc(board)+'.bin.');return}
  if(!named&&!confirm('The file name does not say which board it is for, so this page cannot check it. '
    +'An image for another board starts on the wrong pins. Install '+f.name+' on this '+(board?board+' board':'bridge')+' anyway?'))return;
  // Disabled across the check: upload() disables it too, but only once the check is done, and a
  // second click in between would start a second OTA sharing this progress bar.
  $('#ota_btn').disabled=true;
  if(!await adminProven('#ota_msg')){$('#ota_btn').disabled=false;return}
  upload('/api/v1/ota'+(named?'?board='+encodeURIComponent(named):''),f,f.name,'#ota_btn','#ota_prog','#ota_msg',
    'Verified and installed. Rebooting into the new firmware — this page reloads by itself when it is back.');
}
async function installUpdate(){
  const board=(S&&S.bridge&&S.bridge.board_id)||'';
  const asset=(updLatest&&(updLatest.boards||{})[board])||null;
  if(!asset)return;
  $('#upd_btn').disabled=true;
  if(!await adminProven('#upd_msg')){$('#upd_btn').disabled=false;return}
  say('#upd_msg','','Downloading '+esc(asset.file)+'…');
  let blob;
  try{
    const r=await fetch(UPDATE_FEED+asset.file,{cache:'no-store'});
    if(!r.ok)throw new Error('HTTP '+r.status);
    blob=await r.blob();
  }catch(e){
    $('#upd_btn').disabled=false;
    say('#upd_msg','err','Could not download the image: '+esc(e.message)+' — nothing was sent to the bridge.');
    return;
  }
  // Checked here even though the firmware hashes it: it costs nothing and turns "the firmware
  // refused it" into "the download was truncated", which is a different problem with a
  // different fix.
  if(asset.size&&blob.size!==asset.size){
    $('#upd_btn').disabled=false;
    say('#upd_msg','err','Download is '+blob.size+' bytes, expected '+asset.size+' — truncated. Nothing was sent to the bridge.');
    return;
  }
  // board and sha256 both travel: the firmware refuses an image built for another board, and one
  // that does not hash to what the release promised -- before the boot partition flips.
  upload('/api/v1/ota?board='+encodeURIComponent(board)+'&sha256='+encodeURIComponent(asset.sha256||''),
    blob,asset.file,'#upd_btn','#upd_prog','#upd_msg',
    'Verified and installed. Rebooting into '+esc(updLatest.version)+' — this page reloads by itself when it is back.');
}

// ---------------- timezones ----------------
// [city, POSIX TZ, IANA name] per region, taken from the IANA tzdata (no generator in this
// repo): a hand edit must keep each POSIX string in step with its IANA name.
// The firmware only ever receives the POSIX string; the IANA name is stored alongside purely so
// this dropdown can re-select the exact city that was picked (many cities share one POSIX
// string).
const TZ={"Europe":[["Amsterdam","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Amsterdam"],["Andorra","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Andorra"],["Astrakhan","<+04>-4","Europe/Astrakhan"],["Athens","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Athens"],["Belfast","GMT0BST,M3.5.0/1,M10.5.0","Europe/Belfast"],["Belgrade","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Belgrade"],["Berlin","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Berlin"],["Bratislava","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Bratislava"],["Brussels","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Brussels"],["Bucharest","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Bucharest"],["Budapest","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Budapest"],["Busingen","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Busingen"],["Chisinau","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Chisinau"],["Copenhagen","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Copenhagen"],["Dublin","GMT0IST,M3.5.0/1,M10.5.0","Europe/Dublin"],["Gibraltar","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Gibraltar"],["Guernsey","GMT0BST,M3.5.0/1,M10.5.0","Europe/Guernsey"],["Helsinki","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Helsinki"],["Isle of Man","GMT0BST,M3.5.0/1,M10.5.0","Europe/Isle_of_Man"],["Istanbul","<+03>-3","Europe/Istanbul"],["Jersey","GMT0BST,M3.5.0/1,M10.5.0","Europe/Jersey"],["Kaliningrad","EET-2","Europe/Kaliningrad"],["Kiev","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Kiev"],["Kirov","MSK-3","Europe/Kirov"],["Kyiv","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Kyiv"],["Lisbon","WET0WEST,M3.5.0/1,M10.5.0","Europe/Lisbon"],["Ljubljana","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Ljubljana"],["London","GMT0BST,M3.5.0/1,M10.5.0","Europe/London"],["Luxembourg","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Luxembourg"],["Madrid","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Madrid"],["Malta","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Malta"],["Mariehamn","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Mariehamn"],["Minsk","<+03>-3","Europe/Minsk"],["Monaco","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Monaco"],["Moscow","MSK-3","Europe/Moscow"],["Nicosia","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Nicosia"],["Oslo","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Oslo"],["Paris","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Paris"],["Podgorica","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Podgorica"],["Prague","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Prague"],["Riga","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Riga"],["Rome","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Rome"],["Samara","<+04>-4","Europe/Samara"],["San Marino","CET-1CEST,M3.5.0,M10.5.0/3","Europe/San_Marino"],["Sarajevo","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Sarajevo"],["Saratov","<+04>-4","Europe/Saratov"],["Simferopol","MSK-3","Europe/Simferopol"],["Skopje","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Skopje"],["Sofia","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Sofia"],["Stockholm","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Stockholm"],["Tallinn","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Tallinn"],["Tirane","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Tirane"],["Tiraspol","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Tiraspol"],["Ulyanovsk","<+04>-4","Europe/Ulyanovsk"],["Uzhgorod","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Uzhgorod"],["Vaduz","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Vaduz"],["Vatican","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Vatican"],["Vienna","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Vienna"],["Vilnius","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Vilnius"],["Volgograd","MSK-3","Europe/Volgograd"],["Warsaw","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Warsaw"],["Zagreb","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Zagreb"],["Zaporozhye","EET-2EEST,M3.5.0/3,M10.5.0/4","Europe/Zaporozhye"],["Zurich","CET-1CEST,M3.5.0,M10.5.0/3","Europe/Zurich"]],"America":[["Anchorage","AKST9AKDT,M3.2.0,M11.1.0","America/Anchorage"],["Argentina/Buenos Aires","<-03>3","America/Argentina/Buenos_Aires"],["Bogota","<-05>5","America/Bogota"],["Caracas","<-04>4","America/Caracas"],["Chicago","CST6CDT,M3.2.0,M11.1.0","America/Chicago"],["Denver","MST7MDT,M3.2.0,M11.1.0","America/Denver"],["Halifax","AST4ADT,M3.2.0,M11.1.0","America/Halifax"],["Havana","CST5CDT,M3.2.0/0,M11.1.0/1","America/Havana"],["Lima","<-05>5","America/Lima"],["Los Angeles","PST8PDT,M3.2.0,M11.1.0","America/Los_Angeles"],["Mexico City","CST6","America/Mexico_City"],["New York","EST5EDT,M3.2.0,M11.1.0","America/New_York"],["Phoenix","MST7","America/Phoenix"],["Santiago","<-04>4<-03>,M9.1.6/24,M4.1.6/24","America/Santiago"],["Sao Paulo","<-03>3","America/Sao_Paulo"],["St Johns","NST3:30NDT,M3.2.0,M11.1.0","America/St_Johns"],["Toronto","EST5EDT,M3.2.0,M11.1.0","America/Toronto"],["Vancouver","MST7","America/Vancouver"]],"Asia":[["Almaty","<+05>-5","Asia/Almaty"],["Baghdad","<+03>-3","Asia/Baghdad"],["Baku","<+04>-4","Asia/Baku"],["Bangkok","<+07>-7","Asia/Bangkok"],["Dhaka","<+06>-6","Asia/Dhaka"],["Dubai","<+04>-4","Asia/Dubai"],["Ho Chi Minh","<+07>-7","Asia/Ho_Chi_Minh"],["Hong Kong","HKT-8","Asia/Hong_Kong"],["Jakarta","WIB-7","Asia/Jakarta"],["Jerusalem","IST-2IDT,M3.4.4/26,M10.5.0","Asia/Jerusalem"],["Kabul","<+0430>-4:30","Asia/Kabul"],["Karachi","PKT-5","Asia/Karachi"],["Kathmandu","<+0545>-5:45","Asia/Kathmandu"],["Kolkata","IST-5:30","Asia/Kolkata"],["Kuala Lumpur","<+08>-8","Asia/Kuala_Lumpur"],["Manila","PST-8","Asia/Manila"],["Riyadh","<+03>-3","Asia/Riyadh"],["Seoul","KST-9","Asia/Seoul"],["Shanghai","CST-8","Asia/Shanghai"],["Singapore","<+08>-8","Asia/Singapore"],["Taipei","CST-8","Asia/Taipei"],["Tashkent","<+05>-5","Asia/Tashkent"],["Tbilisi","<+04>-4","Asia/Tbilisi"],["Tehran","<+0330>-3:30","Asia/Tehran"],["Tokyo","JST-9","Asia/Tokyo"],["Yangon","<+0630>-6:30","Asia/Yangon"]],"Africa":[["Abidjan","GMT0","Africa/Abidjan"],["Accra","GMT0","Africa/Accra"],["Addis Ababa","EAT-3","Africa/Addis_Ababa"],["Algiers","CET-1","Africa/Algiers"],["Cairo","EET-2EEST,M4.5.5/0,M10.5.4/24","Africa/Cairo"],["Casablanca","XXX-2<+01>-1,0/0,J365/23","Africa/Casablanca"],["Johannesburg","SAST-2","Africa/Johannesburg"],["Lagos","WAT-1","Africa/Lagos"],["Nairobi","EAT-3","Africa/Nairobi"],["Tunis","CET-1","Africa/Tunis"]],"Australia":[["Adelaide","ACST-9:30ACDT,M10.1.0,M4.1.0/3","Australia/Adelaide"],["Brisbane","AEST-10","Australia/Brisbane"],["Darwin","ACST-9:30","Australia/Darwin"],["Hobart","AEST-10AEDT,M10.1.0,M4.1.0/3","Australia/Hobart"],["Melbourne","AEST-10AEDT,M10.1.0,M4.1.0/3","Australia/Melbourne"],["Perth","AWST-8","Australia/Perth"],["Sydney","AEST-10AEDT,M10.1.0,M4.1.0/3","Australia/Sydney"]],"Pacific":[["Auckland","NZST-12NZDT,M9.5.0,M4.1.0/3","Pacific/Auckland"],["Fiji","<+12>-12","Pacific/Fiji"],["Guam","ChST-10","Pacific/Guam"],["Honolulu","HST10","Pacific/Honolulu"],["Tahiti","<-10>10","Pacific/Tahiti"]],"Atlantic":[["Azores","<-01>1<+00>,M3.5.0/0,M10.5.0/1","Atlantic/Azores"],["Canary","WET0WEST,M3.5.0/1,M10.5.0","Atlantic/Canary"],["Cape Verde","<-01>1","Atlantic/Cape_Verde"],["Reykjavik","GMT0","Atlantic/Reykjavik"]],"Indian":[["Maldives","<+05>-5","Indian/Maldives"],["Mauritius","<+04>-4","Indian/Mauritius"],["Reunion","<+04>-4","Indian/Reunion"]],"UTC":[["UTC","UTC0","UTC"]]};
const TZBYNAME={};for(const g in TZ)for(const [city,posix,name] of TZ[g])TZBYNAME[name]=posix;
function tzKnown(ntp){
  if(ntp.timezone_name&&TZBYNAME[ntp.timezone_name]===ntp.timezone)return ntp.timezone_name;
  for(const g in TZ)for(const e of TZ[g])if(e[1]===ntp.timezone)return e[2];
  return null;
}
function tzOptions(ntp){
  const sel=tzKnown(ntp);
  let h='';
  for(const g in TZ){
    h+=`<optgroup label="${esc(g)}">`+TZ[g].map(([city,posix,name])=>
      `<option value="${esc(name)}" ${name===sel?'selected':''}>${esc(city)}</option>`).join('')+'</optgroup>';
  }
  return h+`<option value="__custom" ${sel===null?'selected':''}>Custom (POSIX string)…</option>`;
}

// ---------------- paint and refresh ----------------
/// True while the reader is in the middle of using a control on the current tab.
///
/// Every paint replaces a tab's innerHTML wholesale, which destroys and rebuilds the elements
/// inside it. Do that to an OPEN <select> and it shuts, and refresh() can run once a second, so
/// a long list could not be read. A half-typed address or label is lost the same way.
///
/// Asked of the focused element rather than of a flag, because the question is "is somebody
/// using this right now", and a select holds focus for exactly as long as its popup is open.
/// A repaint requested BY the page -- a wizard step, a driver change -- calls its paint
/// function directly and is unaffected; only the timer-driven path defers.
function readerIsBusy(){
  // Text selected on the tab in front: someone is about to copy a reading, and a rebuild drops
  // the selection. Only the timer asks this -- a tab switch or an action still draws (paint()),
  // so a selection left behind cannot keep a tab showing old readings.
  const sel=window.getSelection&&getSelection(), pane=$('#'+tab);
  if(sel&&!sel.isCollapsed&&pane&&pane.contains(sel.anchorNode))return true;
  const el=document.activeElement;
  if(!el||el===document.body)return false;
  const tag=el.tagName;
  if(tag==='SELECT'||tag==='TEXTAREA')return true;
  if(tag!=='INPUT')return false;
  // Only the ones a repaint can actually rob. A checkbox commits the moment it is clicked and
  // then KEEPS focus, so counting it here would freeze its tab for as long as the reader sits
  // looking at the box they just ticked -- silently, which is the worse failure of the two.
  // Buttons are excluded by the same test: a nav button holds focus after a tab switch, and
  // treating that as "busy" would have stopped the Live tab updating the moment you opened it.
  return !['checkbox','radio','button','submit','reset'].includes((el.type||'').toLowerCase());
}
/// Last signature drawn per tab, so a tab whose content has not moved is left alone.
let drawn={};
/// Redraws only when something the tab SHOWS has changed.
///
/// Rebuilding identical markup is not free. innerHTML replaces the elements underneath it, and
/// everything the reader put there that is not in the configuration goes with them: a ticked
/// box, a chosen file, an open dropdown, the scroll position.
///
/// The signature must contain what the tab RENDERS and nothing that merely ticks beside it (the
/// clock would change it every second). Fields that move on their own are updated in place
/// instead; see liveFields().
function drawIfChanged(key,signature,draw){
  const sig=JSON.stringify(signature);
  if(drawn[key]===sig)return;
  drawn[key]=sig;
  draw();
}
/// The bridge clock: its last reading plus the time since that reading arrived. /status is not
/// fetched every second, so the clock ticks here -- and liveFields() uses the same text, so a
/// repaint between fetches does not snap it back to the older reading.
function clockText(){
  const b=(S&&S.bridge)||{};
  if(!b.time_synced)return 'not synced';
  if(!b.time)return '—';
  const t=new Date(new Date(b.time.replace(' ','T')).getTime()+Date.now()-sAt);
  if(isNaN(t))return b.time;
  const z=n=>String(n).padStart(2,'0');
  return `${t.getFullYear()}-${z(t.getMonth()+1)}-${z(t.getDate())} ${z(t.getHours())}:${z(t.getMinutes())}:${z(t.getSeconds())}`;
}
/// The handful of readouts that move without anything being configured. Written straight into
/// their own nodes, so the card around them is never rebuilt to keep a clock ticking.
function liveFields(){
  const b=(S&&S.bridge)||{};
  const wifi=$('#bridge_wifi'), clock=$('#bridge_clock');
  if(wifi)wifi.textContent=b.wifi_rssi_dbm!=null?' · '+b.wifi_rssi_dbm+' dBm':'';
  if(clock)clock.textContent=clockText();
  const d=liveDiag();
  const set=(id,html)=>{const e=$(id);if(e)e.innerHTML=html};
  set('#h_polls',`${esc(sp(d.poll_success_total??'—'))}<span class="u"> · ${esc(sp(d.poll_failure_total??'—'))} failed</span>`);
  // "—" until the diagnostics have loaded, not 0: "0 bus errors" is the all-clear reading, and
  // a first fetch that failed or is still on its way has measured nothing.
  const bus=[d.checksum_error_total,d.rs485_timeout_total,d.invalid_frame_total];
  set('#h_bus',`${esc(bus.some(v=>v==null)?'—':sp(bus.reduce((a,v)=>a+v,0)))}<span class="u"> since boot</span>`);
  set('#h_mem',`${esc(kb(d.free_heap_bytes))}<span class="u"> · low ${esc(kb(d.minimum_free_heap_bytes))}</span>`);
  set('#h_up',`${esc(d.uptime_seconds!=null?up(d.uptime_seconds):'—')}<span class="u"> · ${esc(why(d.reset_reason,d))}</span>`);
  // The whole Counters card, not four tiles: everything in it moves, and the tile above it
  // showing a different uptime from the row below was the tell that half of it had frozen.
  const counters=$('#h_counters');
  if(counters)counters.innerHTML=countersHtml();
}
/// A repaint somebody ASKED for. Always draws, whatever is open or focused: opening a panel,
/// switching tabs, saving a form. Anything that skipped here would be a button that does
/// nothing.
///
/// The guards belong in paintTick(), not here: togglePanel() calls paint() straight after
/// setting `panel`, so a guard in paint() would leave every Change button on the Bridge and
/// Integrations tabs opening a panel that is never rendered. The Inverters tab redraws through
/// loadInverters() instead.
function paint(){ paintChrome(); liveFields(); drawTab(false); }
/// The five-second refresh arriving. Same drawing, but it yields to whoever is using the page.
function paintTick(){
  paintChrome();
  liveFields();
  // The chrome above is a handful of text nodes and always safe to redraw. The tab below is
  // not, so a reader mid-interaction keeps what is on screen until they are done with it.
  if(readerIsBusy())return;
  // An OPEN PANEL is work in progress, and the timer must not rebuild underneath it. Focus
  // alone does not cover it: a firmware upload showing progress, a raw-bus recording or a
  // discovery sweep hold no focus. liveFields() has already run, so the numbers beside the
  // panel stay current; only the markup is frozen, and only while a panel is open.
  if(panel)return;
  drawTab(true);
}
function drawTab(timer){
  const b=(S&&S.bridge)||{};
  if(tab==='live')paintLive();
  else if(tab==='inv')paintInverters(timer);
  // Configuration AND the connection states this tab exists to report: without them an MQTT
  // drop or a Modbus client attaching would not change the signature, and the page would keep
  // showing what was true a minute ago.
  else if(tab==='int')drawIfChanged('int',
    [cfg,panel,pending.length,b.mqtt_connected,b.modbus_listening,b.modbus_clients,
     ((S&&S.devices)||[]).length],
    paintInt);
  // Structure only: which filter, whether the log is paused, the level in the dropdown, and
  // whether a crash dump is on board. Not one counter -- those tick every poll, and including
  // them would rebuild the log and throw the reader back to the top of it every few seconds.
  else if(tab==='health')drawIfChanged('health',
    [logFilter,logPaused,cfg&&cfg.logging&&cfg.logging.level,!!diag,
     (diag||{}).coredump_present,(diag||{}).coredump_task,(diag||{}).coredump_pc,
     // Signed in or not: the log block offers a sign-in link instead of the log itself, so it
     // is structure.
     (diag||{}).coredump_cause_name,!!sessionStorage.getItem('hg_auth')],
    paintHealth);
  // Configuration, the restart queue, which panel is open, and the two identity fields that
  // only change across an update. NOT the clock and NOT the signal strength -- liveFields()
  // above keeps those current without touching anything around them.
  else if(tab==='bridge')drawIfChanged('bridge',
    [cfg,panel,pending,b.firmware_version,b.hostname,b.board_id,b.time_synced,updLatest],
    paintBridge);
}
// One refresh in flight at a time. Every SSE event calls this, about once a second, and on WiFi
// a /status reply can take two or three seconds: without the guard the requests pile up on the
// bridge, and the first refresh races the first event so /config, /diagnostics and /drivers are
// fetched more than once. A call that lands mid-flight is not dropped -- it asks for exactly one
// more pass when the current one finishes, so nothing goes stale.
let refreshBusy=false, refreshAgain=false, bootTried=0;

// A new boot, seen from here: the version changed (an OTA) or the uptime went backwards (any
// restart -- asked for, a watchdog, a power cut). Everything this page holds beyond /status
// belongs to the bridge as it was: the config, the driver list, capabilities, the list of
// changes waiting for a restart, and after an OTA the page's own code, which ships inside the
// firmware. So the page reloads itself, back to the tab it was on. One exception: a restart this
// page did not ask for, while a form is open or a field has focus -- reloading then would throw
// away what someone is typing, so the banner says what happened and offers the reload instead.
let lastBoot=null, restarting=0, bootChanged=false, sawGap=false;
// The uptime test allows for the time between the two samples: a tab left in the background saw
// 20 s, came back ten minutes later and read 400 s -- larger, yet a new boot. 30 s of slack
// covers request latency (a /status times out at 10 s); a restart both quicker than that and
// unseen in between is the one this misses -- unless this page asked for it and has lost the
// bridge since (gap), which is a restart whatever the uptime says.
function isNewBoot(prev,b,now,gap){
  if(!prev)return false;
  if(gap||prev.v!==b.firmware_version)return true;
  if(b.uptime_seconds==null||prev.up==null)return false;
  return b.uptime_seconds<prev.up+(now-prev.at)/1000-30;
}
// A restart this page asked for counts as asked for while it can still be under way: two minutes
// is longer than any restart this firmware does. Past that a reload is no longer the answer to
// the click, and a later, unrelated restart must not take it as one while someone is typing.
function askedForRestart(now){return !!restarting&&now-restarting<120000}
function reloadHere(){try{sessionStorage.setItem('hg_tab',tab)}catch(e){}location.reload()}
function newBootAction(versionChanged,askedFor,typing){
  return versionChanged||askedFor||!typing?'reload':'banner';
}
function onNewBoot(versionChanged){
  if(newBootAction(versionChanged,askedForRestart(Date.now()),!!(panel||readerIsBusy()))==='reload')reloadHere();
  else bootChanged=true;
}
async function refresh(){
  if(refreshBusy){refreshAgain=true;return}
  refreshBusy=true;
  try{await refreshOnce()}
  finally{refreshBusy=false;if(refreshAgain){refreshAgain=false;refresh()}}
}
async function refreshOnce(){
  lastFetch=Date.now();
  try{
    S=await getJson('/api/v1/status');
    sAt=Date.now();
    const bb=S.bridge||{};
    const gap=sawGap&&askedForRestart(Date.now());sawGap=false;
    if(isNewBoot(lastBoot,bb,Date.now(),gap)){onNewBoot(lastBoot.v!==bb.firmware_version);if(!bootChanged)return}
    lastBoot={v:bb.firmware_version,up:bb.uptime_seconds,at:Date.now()};
    // One request feeds the whole Live tab: /status already carries devices[] and totals, so
    // the fleet rows need no per-device fetch. The sparkline series come from here too.
    const tot=S.totals||{}, fleet=S.devices||[];
    // Same question, same answer as the headline above it: see isFleet().
    // One sample per POLL, not per fetch: see newPoll(). The total moves when any device was read.
    const up=bb.uptime_seconds;
    const moved=fleet.filter(f=>newPoll('d:'+f.id,up,f.last_successful_poll_seconds_ago));
    const allMoved=fleet.length?moved.length>0:newPoll('all',up,(S.device||{}).last_successful_poll_seconds_ago);
    if(allMoved){
      if(isFleet(S))record('all',tot.ac_power_w);
      else record('all',(S.measurements&&S.measurements['ac.power.total']||{}).value);
    }
    for(const f of moved)record('d:'+f.id,f.ac_power_w);
    saveHist();
    // /config, then /diagnostics (unauthenticated, and every tab shows something from it), but
    // NOT awaited: the first paint needs only /status. They still go one after the other, so the
    // board sees no more requests at once. Each repaints when it lands; drawTab's signatures
    // carry cfg and diag, so the tabs that use them redraw.
    // At most one round per 10 s, so a request that fails is not retried every tick.
    if((!cfg||!diag)&&Date.now()-bootTried>10000){
      bootTried=Date.now();
      (async()=>{
        if(!cfg){
          // A cfg some other path set meanwhile (a save, the wizard) is newer: kept.
          try{const c=await getJson('/api/v1/config');if(!cfg)cfg=c;paintTick()}catch(e){}
        }
        if(!diag){await loadDiag();if(diag)paintTick()}
      })();
    }
    if(!drivers&&(tab==='inv'))
      {try{drivers=await getJson('/api/v1/drivers')}catch(e){}}
    // Once per page load, and only when it is switched on. Fired here because this is the first
    // moment the running version is known -- and only once cfg is in, or updatesEnabled() would
    // fetch /config a second time alongside the request started above.
    if(!window.__updChecked&&cfg){
      window.__updChecked=true;
      updatesEnabled().then(on=>{if(on)checkForUpdate(false).then(()=>{if(tab==='bridge')updRender()})});
    }
    if(!baMaps&&tab==='inv')
      {try{baLast=await getJson('/api/v1/bus-address');baMaps=baLast.profiles||[]}catch(e){}}
    if(tab==='health'){if(diagStale())await loadDiag();paintTick();if(!logPaused)loadLogs(false);return}
    if(tab==='inv')loadInverters(false);
    paintTick();
  }catch(e){
    const el=$('#banner');
    // Asked for: not an alarm. Two minutes is longer than any restart this firmware does; past
    // it the bridge has not come back, and that is one.
    if(askedForRestart(Date.now())){
      sawGap=true;
      el.textContent='Restarting — waiting for the bridge to come back ('+Math.round((Date.now()-restarting)/1000)+' s).';
      showBanner(el,false);
    }else{
      el.textContent='Cannot reach the bridge: '+e.message;
      showBanner(el,true);
    }
    // The Inverters cards are only repainted by their own loader, which /status succeeding is
    // what normally starts. With the bridge silent it never ran, and the cards kept saying
    // "replied 3 s ago". Its own failure is what marks them as held (invHeldMs) and repaints.
    if(tab==='inv')loadInverters(false);
  }
}

// SSE is an optimisation, not the transport: if it drops, the interval below keeps the page
// live. And while it IS alive the interval backs off to a heartbeat, so a fixed 5 s poll does
// not run on top of an event stream emitting up to once a second, on the board that is also
// driving the RS485 bus.
let es=null, lastEvent=0, sseRetry=0, lastFetch=0, lastPolls=null, sAt=0;
// The event fires about once a second, but the inverter is polled every few seconds at best, so
// most events carry nothing /status would not repeat. It names the poll count; refetch when that
// moved, or when the last fetch is 5 s old -- the floor that keeps the chips, uptime and memory
// moving between polls. An event without the count (older firmware) refetches.
function stateWantsRefresh(data,now){
  let p=null;
  try{p=JSON.parse(data).polls}catch(e){}
  if(p==null||p!==lastPolls||now-lastFetch>=5000){lastPolls=p;return true}
  return false;
}
// No stream while the tab is hidden, and never two: a pending retry finds one already open and
// leaves it. A tab forgotten in the background would otherwise hold one of the bridge's four SSE
// slots (kMaxSseClients) and fetch /status every second for as long as the browser stayed open.
function connect(){
  if(document.hidden||es)return;
  try{
    const s=es=new EventSource('/api/v1/events');
    s.addEventListener('open',()=>{sseRetry=0});
    s.addEventListener('state',ev=>{lastEvent=Date.now();if(stateWantsRefresh(ev.data,lastEvent))refresh()});
    // Backoff with jitter, 5-10 s first and at most a minute: tabs refused at the client cap,
    // or all of them on a bridge that is rebooting, must not come back in lockstep.
    s.onerror=()=>{
      s.close();if(es!==s)return;  // already replaced or closed on purpose: nothing to retry
      es=null;retryConnect();
    };
  }catch(e){es=null;retryConnect()}
}
function retryConnect(){setTimeout(connect,Math.min(60000,10000*2**sseRetry++)*(0.5+Math.random()/2))}
function onVisibility(){
  if(document.hidden){if(es){es.close();es=null}}
  else{refresh();connect()}
}
document.addEventListener('visibilitychange',onVisibility);
// Back to the tab a reload after a restart left (reloadHere); a plain reload starts on Live.
let tab0=null;try{tab0=sessionStorage.getItem('hg_tab');sessionStorage.removeItem('hg_tab')}catch(e){}
if(tab0&&TABS.includes(tab0)&&tab0!==tab)goTab(tab0);else refresh();
connect();
setInterval(()=>{if(!document.hidden&&Date.now()-lastEvent>15000)refresh()},5000);
// The clock ticks between fetches (see clockText). It stops once the last reading is 15 s old:
// a bridge that stopped answering should not show a clock that looks alive.
// The "last reply N s ago" on the Live and Inverters tabs ticks with it (tickAges, tickInvAges).
setInterval(()=>{const c=$('#bridge_clock');if(c&&Date.now()-sAt<15000)c.textContent=clockText();tickAges();tickInvAges()},1000);
</script></body></html>
)HTML";

}  // namespace heliograph::web
