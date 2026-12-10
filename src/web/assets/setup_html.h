// SPDX-License-Identifier: MIT
//
// The setup portal, served on the Heliograph-Setup-XXXX access point.
//
// Separate from index.html on purpose: at this point there is no network, no device and no
// data -- showing a dashboard full of dashes would only confuse. This page has exactly one
// job, and it says so.

#pragma once

#include <pgmspace.h>

namespace heliograph::web {

inline const char kSetupHtml[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Heliograph setup</title>
<!-- The icon ships INSIDE the page rather than as /favicon.ico, which is why there is no
     route for it. A browser asks for /favicon.ico on its own unless the document names an
     icon, and that request was reaching a server with no handler for it: a 404 in every
     visitor's console, on every load, for a file that was never going to exist.
     A data: URI costs one line in a page that is gzipped into flash, and no second request
     to a web task that serves one client at a time. SVG so it stays sharp at any size
     without shipping several rasters.
     Square linecaps, not round: at 16 px the four DIAGONAL rays do not land on the pixel
     grid, and rounded ends anti-alias them into pale smudges while the cardinal four stay
     crisp -- a lopsided blur rather than a sun. Judged by rasterising at 16 px and looking
     at the pixels, which is not what magnifying the SVG shows: vector art scales cleanly
     and hides exactly this.
     Spaces are percent-encoded: a raw space is not legal in a URI, and while every
     browser tolerates one here, two reviewers read the same line and stopped at it.
     Thirteen bytes gzipped per page is a cheap answer to that. The amber is the same literal as the dashboard's icon, which
     takes it from that page's accent; this page has no accent of its own. -->
<link rel="icon" type="image/svg+xml" href="data:image/svg+xml,%3Csvg%20xmlns='http://www.w3.org/2000/svg'%20viewBox='0%200%2016%2016'%3E%3Ccircle%20cx='8'%20cy='8'%20r='3.4'%20fill='%23e0a028'/%3E%3Cg%20stroke='%23e0a028'%20stroke-width='2'%20stroke-linecap='butt'%3E%3Cpath%20d='M8%201v2M8%2013v2M1%208h2M13%208h2M3.05%203.05l1.4%201.4M11.55%2011.55l1.4%201.4M12.95%203.05l-1.4%201.4M4.45%2011.55l-1.4%201.4'/%3E%3C/g%3E%3C/svg%3E"><style>
:root{--bg:#141415;--card:#1b1b1d;--fg:#ededed;--dim:#a1a1a6;--ok:#4cc38a;--bad:#ec5d62;--line:#2c2c2f;--field:#6e6e72}
@media(prefers-color-scheme:light){:root{--bg:#fafafa;--card:#fff;--fg:#171717;--dim:#5c5c61;--ok:#15803d;--bad:#dc2626;--line:#e4e4e7;--field:#8a8a8e}}
*{box-sizing:border-box}body{margin:0;padding:24px;font:0.9375rem/1.55 system-ui,-apple-system,sans-serif;
background:var(--bg);color:var(--fg);display:flex;justify-content:center}
.w{max-width:420px;width:100%}
h1{font-size:1.25rem;font-weight:600;margin:0 0 4px}
/* Card title: a heading for the outline, drawn exactly as the <b> it replaced. */
h2{display:inline;margin:0;font:inherit;font-weight:bolder}
p.sub{color:var(--dim);margin:0 0 20px}
.card{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:16px;margin-bottom:12px}
label{display:block;font-size:0.8125rem;color:var(--dim);margin:12px 0 4px}
/* Fields use --field, which keeps 3 to 1 against the card in both themes; --line does not. */
input,select{width:100%;padding:8px 12px;border-radius:8px;border:1px solid var(--field);
background:var(--bg);color:var(--fg);font:inherit}
button{width:100%;margin-top:16px;padding:12px;border:0;border-radius:8px;background:var(--fg);
color:var(--bg);font:inherit;font-weight:500;cursor:pointer}
button:disabled{opacity:.5;cursor:default}
label.check{display:flex;gap:8px;align-items:center;color:var(--fg);font-size:0.875rem;margin:12px 0 0}
input[type=checkbox]{width:auto}
.msg{padding:12px;border-radius:8px;margin-top:12px;display:none}
.msg.err{background:color-mix(in srgb,var(--bad) 12%,transparent);border:1px solid var(--bad);display:block}
.msg.ok{background:color-mix(in srgb,var(--ok) 12%,transparent);border:1px solid var(--ok);display:block}
.hint{font-size:0.75rem;color:var(--dim);margin-top:4px}
/* Only the restore preview uses a table here. Same rules as the dashboard's, so the two pages
   still read as one product. */
table{width:100%;border-collapse:collapse;font-size:0.8125rem;margin-top:8px}
td,th{text-align:left;padding:4px 8px;border-bottom:1px solid var(--line);vertical-align:top;
  word-break:break-word}
th{color:var(--dim);font-weight:500;font-size:0.75rem}
th[scope=row]{font:inherit;color:var(--fg)}
tr:last-child th[scope=row]{border-bottom:0}
tr:last-child td{border-bottom:0}
/* Visually hidden, still read. The two live regions below are the page's only voice for a
   screen reader: every message and every restore result goes through them. */
.sr{position:absolute;width:1px;height:1px;margin:-1px;padding:0;overflow:hidden;clip:rect(0 0 0 0);white-space:nowrap;border:0}
</style></head><body>
<div id="srs" class="sr" role="status"></div><div id="sra" class="sr" role="alert"></div>
<main class="w">
<h1>Heliograph setup</h1>
<p class="sub">Connect this bridge to your network.</p>

<form id="f" class="card">
  <label for="ssid">WiFi network</label>
  <select id="ssid" aria-describedby="ssidhint"><option value="">scanning…</option></select>
  <div class="hint" id="ssidhint">Not listed? Pick “Other…” and type the name.</div>

  <label for="ssid2" id="ssid2l" style="display:none">Network name</label>
  <input id="ssid2" style="display:none" autocomplete="off" aria-required="true">

  <label for="pw">WiFi password</label>
  <input id="pw" type="password" autocomplete="new-password">
  <div class="hint" id="pwhint" style="display:none">Leave empty to keep the password already
  stored for this network.</div>

  <label for="admin">Admin password</label>
  <input id="admin" type="password" autocomplete="new-password" aria-required="true" aria-describedby="adminhint">
  <div class="hint" id="adminhint">Required, at least 8 characters. Protects settings, OTA and reboot. There is no
  default.</div>

  <label for="admin2">Admin password (again)</label>
  <input id="admin2" type="password" autocomplete="new-password" aria-required="true" aria-describedby="admin2hint">
  <div class="hint" id="admin2hint">Type it twice — a typo here means holding BOOT for 5 seconds to factory-reset,
  or re-flashing over USB.</div>

  <!-- Shown only when this bridge already has an admin password, i.e. the setup network came
       back after a WiFi outage rather than on first boot. Then the new-password fields above are
       hidden and this one authenticates the change instead. -->
  <div id="reauth" style="display:none">
    <!-- Typed, not fetched. The username used to come from GET /api/v1/config, which is
         unauthenticated -- so this page's convenience was the reason every LAN reader was
         handed half of the bridge's login. Defaults to the factory value. -->
    <label for="curuser">Admin username</label>
    <input id="curuser" autocomplete="username" autocapitalize="none" autocorrect="off"
           spellcheck="false" value="admin">
    <label for="cur">Admin password</label>
    <input id="cur" type="password" autocomplete="current-password" aria-required="true" aria-describedby="curhint">
    <div class="hint" id="curhint">This bridge is already set up, so changing its network needs the admin
    password you chose. Forgotten it? Hold <b>BOOT</b> for ~5 seconds while the board is running
    to erase the configuration and start over.</div>
  </div>

  <!-- Checking what was typed is the cheap way to catch the typo that costs a factory reset,
       for anyone who types slowly or cannot see the dots well. autocomplete=off, so a Back or a
       reload does not restore the box ticked over fields that are hidden again. -->
  <label class="check"><input id="showpw" type="checkbox" autocomplete="off"> Show passwords</label>

  <button id="b" type="submit">Save and restart</button>
  <div id="m" class="msg"></div>
</form>

<!-- The other way in. A board that has just been factory-reset, or a replacement board for one
     that died, does not need its WiFi typed and then twenty settings re-entered by hand: the
     backup carries all of them. This is the context that makes the feature worth having, which
     is why it is on the setup page and not only in Settings. -->
<div class="card">
  <h2>Restore from a backup</h2>
  <p class="hint" style="margin-top:8px">Have a configuration backup from this or another
  Heliograph? Apply it here instead of filling in the form. You will see exactly what it
  changes before anything happens.</p>
  <label for="rsf">Backup file (.json)</label>
  <input id="rsf" type="file" accept=".json,application/json">
  <button id="rsb" type="button" onclick="previewRestore()">Show what it would change</button>
  <div id="rm" class="msg"></div>
  <div id="rp"></div>
</div>

<div class="card">
  <p class="sub" style="margin:0">After saving, the bridge restarts and joins your network.
  This setup network disappears. Find it again by its hostname, or via your router.</p>
  <!-- This page asks for a network and a password and nothing about the inverter, so it used to
       end reading like the end of the job. It is not: the bridge arrives on the LAN knowing
       nothing about what is on the RS485 pair, and the owner who thinks they are finished meets
       a dashboard with no production on it. One sentence, here, where the expectation is set. -->
  <p class="sub" style="margin:8px 0 0">One thing is left after that: telling it which inverter
  it is wired to. Open <b>Inverters</b> on the dashboard and let it search — the RS485 pair (A, B
  and ground) needs to be connected first.</p>
</div>
</main>
<script>
const $=s=>document.getElementById(s);
// Emptied first, so the same message twice is still spoken the second time.
const announce=(t,urgent)=>{const r=$(urgent?'sra':'srs');r.textContent='';setTimeout(()=>{r.textContent=t},30)};
// Editing a field that a refusal marked takes the mark and the tie to the message off again.
const unmarkField=f=>{if(!f.getAttribute||f.getAttribute('aria-invalid')!=='true')return;
  f.removeAttribute('aria-invalid');
  const d=(f.getAttribute('aria-describedby')||'').split(' ').filter(x=>x&&x!=='m');
  if(d.length)f.setAttribute('aria-describedby',d.join(' '));else f.removeAttribute('aria-describedby')};
const unmark=e=>unmarkField(e.target);
document.addEventListener('input',unmark);document.addEventListener('change',unmark);
// Shown as text, a password is no longer spared by the phone keyboard, so these are off on all
// four fields: no capitals, no autocorrect, no spellcheck, nothing learned into its predictions.
const PWS=['pw','admin','admin2','cur'];
for(const id of PWS){const f=$(id);f.autocapitalize='none';f.setAttribute('autocorrect','off');f.spellcheck=false}
const showPw=on=>{$('showpw').checked=on;for(const id of PWS)$(id).type=on?'text':'password'};
document.addEventListener('change',e=>{if(e.target.id==='showpw')showPw(e.target.checked)});
const msg=(t,ok)=>{const m=$('m');m.textContent=t;m.className='msg '+(ok?'ok':'err');announce(t,!ok)};
const esc=s=>String(s??'').replace(/[<>&"']/g,c=>({'<':'&lt;','>':'&gt;','&':'&amp;','"':'&quot;',"'":'&#39;'}[c]));

// Basic auth by hand: fetch() will not surface the browser's credential dialog reliably, least
// of all in the captive-portal mini-browser this page is usually opened in.
//
// Always UTF-8. btoa() takes a string of code units and only throws above U+00FF, so a plain
// btoa() silently emits LATIN-1 for exactly the range that matters here -- é, ë, ü, ö, ç. The
// firmware compares against the bytes it stored from the setup POST, which are UTF-8, so those
// passwords would never match and the owner would be locked out of their own recovery with
// "password not accepted" (review, 2026-07-25).
// Trimmed: Basic auth compares bytes, and this page is most often opened in a phone's
// captive-portal browser, where a stray autocorrect space is easy and invisible.
function basicAuthHeader(){
  const raw=($('curuser').value.trim()||'admin')+':'+$('cur').value;
  return 'Basic '+btoa(String.fromCharCode(...new TextEncoder().encode(raw)));
}

// Two modes. First boot: no admin password exists, provisioning is open, and the form sets one.
// Reconfigure: this setup network came back because the bridge lost WiFi (a router reboot is
// enough), a password already exists, and provisioning demands it -- so the form authenticates
// and changes only the network. Detected up front rather than on a failed submit, because a 401
// from requestAuthentication() has an empty body and the old code parsed it as JSON.
let reauth=false, modeKnown=false;
const setupReady=fetch('/api/v1/config').then(r=>r.json()).then(c=>{
  const sec=(c&&c.security)||{};
  reauth=!!sec.password_set;
  modeKnown=true;
  if(reauth){
    $('pwhint').style.display='block';$('pw').setAttribute('aria-describedby','pwhint');
    $('reauth').style.display='block';
    // The existing password stays as it is; this flow only moves the bridge to a new network.
    for(const id of ['admin','admin2']){const el=$(id);el.style.display='none';
      const lab=document.querySelector('label[for="'+id+'"]');if(lab)lab.style.display='none';
      if(el.nextElementSibling&&el.nextElementSibling.className==='hint')
        el.nextElementSibling.style.display='none';}
    $('b').textContent='Save network and restart';
  }
}).catch(()=>{
  // Which mode we are in decides whether the form must carry a new admin password or an
  // existing one. Guessing wrong means submitting a body the firmware refuses and then blaming
  // the user's password for it, so the form stays shut until this is actually known.
  msg('Could not read this bridge’s state. Reload the page to try again.');
  $('b').disabled=true;
});

fetch('/api/v1/wifi/scan').then(r=>r.json()).then(d=>{
  const s=$('ssid');s.innerHTML='';
  // Strongest first: the network the user wants is almost always the loudest one.
  (d.networks||[]).sort((a,b)=>b.rssi-a.rssi).forEach(n=>{
    const o=document.createElement('option');
    o.value=n.ssid;o.textContent=`${n.ssid}  (${n.rssi} dBm)${n.open?' — open':''}`;
    s.appendChild(o);
  });
  const o=document.createElement('option');o.value='__other__';o.textContent='Other…';
  s.appendChild(o);
}).catch(()=>{
  // A failed scan must not block setup: the field falls back to free text, and the text box is
  // revealed straight away rather than hidden behind discovering the "Other…" entry. This is the
  // normal path in reconfigure mode, where the scan is admin-gated like provisioning itself.
  $('ssid').innerHTML='<option value="__other__">Other…</option>';
  $('ssid2').style.display='block';$('ssid2l').style.display='block';
});

$('ssid').onchange=e=>{
  const other=e.target.value==='__other__';
  $('ssid2').style.display=other?'block':'none';
  $('ssid2l').style.display=other?'block':'none';
};

$('f').onsubmit=async e=>{
  e.preventDefault();
  // Disabled first, before any await: two quick taps while the mode lookup is still in flight
  // would otherwise fire two provisions.
  $('b').disabled=true;
  // A new attempt starts unmarked: fixing the first admin password field must not leave the
  // second one marked from the last try.
  document.querySelectorAll('[aria-invalid=true]').forEach(unmarkField);
  // Which mode we are in decides what the form must contain. Bounded, because a web task busy
  // with a WiFi scan can leave this pending for seconds and a dead-looking button with no
  // message is worse than an honest one.
  await Promise.race([setupReady, new Promise(r=>setTimeout(r,3000))]);
  if(!modeKnown){
    $('b').disabled=false;
    msg('Could not read this bridge’s state. Reload the page to try again.');
    return;
  }
  // Every rejection has to hand the button back, or the form is dead until a reload. It also
  // marks the field it is about, ties the message to it and moves the focus there, so on a
  // phone the owner lands on the field instead of scrolling back to find it. Moving the focus
  // reads the message as the field's description; when the focus is already there (Enter in
  // that field) nothing moves, so it is announced instead.
  const refuse=(t,id)=>{$('b').disabled=false;const m=$('m');m.textContent=t;m.className='msg err';
    if(!id){announce(t,true);return}
    const f=$(id),d=(f.getAttribute('aria-describedby')||'').split(' ').filter(Boolean);
    f.setAttribute('aria-invalid','true');
    if(!d.includes('m'))f.setAttribute('aria-describedby',[...d,'m'].join(' '));
    if(document.activeElement===f)announce(t,true);else f.focus()};
  const other=$('ssid').value==='__other__';
  const ssid=other?$('ssid2').value.trim():$('ssid').value;
  if(!ssid){refuse('Pick or type a network name.',other?'ssid2':'ssid');return}
  if(reauth){
    if(!$('cur').value){refuse('Enter the admin password for this bridge.','cur');return}
  }else{
    if(!$('admin').value){refuse('An admin password is required.','admin');return}
    // The bridge refuses a shorter one too (security.admin_password); saying it here saves a
    // round trip on a phone joined to the setup AP.
    if($('admin').value.length<8){refuse('The admin password needs at least 8 characters.','admin');return}
    // A typo'd admin password costs a factory reset, so it is the one field worth the
    // friction of typing twice.
    if($('admin').value!==$('admin2').value){refuse('The admin passwords do not match.','admin2');return}
  }
  msg('Saving…',true);
  try{
    const headers={'Content-Type':'application/json'};
    const body={wifi:{ssid}};
    // An absent password leaves the stored one alone; an empty string SETS it to empty. In
    // reconfigure mode the field starts blank while a password is already stored, so sending it
    // unconditionally wiped the credential of anyone reconnecting to the same network -- after
    // which the bridge could never join anything again and sat in the portal forever. On first
    // boot there is nothing to preserve, so an open network still sends the empty value.
    if(!reauth||$('pw').value!=='')body.wifi.password=$('pw').value;
    if(reauth){
      headers['Authorization']=basicAuthHeader();
    }else{
      body.security={admin_password:$('admin').value};
    }
    const r=await fetch('/api/v1/provision',{method:'POST',headers,body:JSON.stringify(body)});
    if(r.status===401){
      refuse('Those admin credentials were not accepted — check the username too if you ever '+
             'changed it. Forgotten them? Hold BOOT for ~5 seconds while the board is running '+
             'to factory-reset it.',reauth?'cur':null);
      return;
    }
    // Tolerate a missing or non-JSON body on ANY status, not just 401. requestAuthentication()
    // answers empty, and a captive-portal interceptor or a truncated response can do the same
    // on other codes -- json() then throws "Unexpected end of JSON input", which is exactly the
    // useless message this rewrite set out to remove rather than relocate.
    const d=await r.json().catch(()=>({}));
    if(!r.ok)throw new Error(d.error?d.error.message:('HTTP '+r.status));
    // The concrete next step, not "find it via your router": this AP is about to vanish
    // and the user needs an address to type on the network they are returning to.
    const host=(d.hostname||'heliograph')+'.local';
    // Saved: the page stays up until the setup network vanishes, and a password shown as text
    // would stay readable over the owner's shoulder all that time.
    showPw(false);
    const m=$('m');m.className='msg ok';
    m.innerHTML='Saved — restarting.<br>Reconnect to your own WiFi, then open '+
      '<b>http://'+host+'</b> (give it ~30 seconds).';
  }catch(err){msg(err.message);$('b').disabled=false}
};

// ---------------- Restore ----------------
// Same two-step flow as the settings page, and the same firmware endpoint. The file is posted
// straight from a FileReader and nothing is staged on the bridge between the two steps, so
// what gets applied is exactly what was previewed.

const rmsg=(t,cls)=>{const m=$('rm');m.textContent=t;m.className='msg '+cls;m.style.display='block';
  if(cls)announce(t,cls==='err')};
let rsPending=null;

// Authenticated exactly like provisioning, and for the same reason: the setup network also
// comes back on an ALREADY-CONFIGURED bridge after a WiFi outage, and its AP is open. Without
// this, anyone in radio range of a bridge whose router had rebooted could overwrite its whole
// configuration -- admin password, broker, relay gates -- from a file.
function restoreHeaders(){
  const h={'Content-Type':'application/json'};
  if(reauth)h['Authorization']=basicAuthHeader();
  return h;
}

async function restorePost(query){
  const f=$('rsf').files[0];
  if(!f){rmsg('Choose a backup file first.','err');return null}
  if(reauth&&!$('cur').value){
    rmsg('This bridge is already set up, so restoring needs its admin password — fill it in above.','err');
    return null;
  }
  const text=rsPending!==null&&query===''?rsPending:await f.text();
  const r=await fetch('/api/v1/config/restore'+query,
    {method:'POST',headers:restoreHeaders(),body:text});
  if(r.status===401){
    rmsg('Those admin credentials were not accepted — check the username too if you ever changed it.','err');
    return null;
  }
  const d=await r.json().catch(()=>({}));
  if(!r.ok){rmsg((d.error&&d.error.message)||('HTTP '+r.status),'err');return null}
  return {text,data:d};
}

async function previewRestore(){
  $('rp').innerHTML='';rsPending=null;
  rmsg('Checking the file…','');
  const out=await restorePost('?dry_run=true');
  if(!out)return;
  rsPending=out.text;
  $('rm').style.display='none';
  const d=out.data, b=d.backup||{};
  const src=[b.firmware_version?'written by firmware '+esc(b.firmware_version):'',
             b.exported_at?'on '+esc(b.exported_at.replace('T',' ').replace('Z',' UTC')):'',
             b.includes_secrets?'<b>contains passwords</b>':'contains no passwords']
            .filter(Boolean).join(' · ');
  if(!d.change_count){
    $('rp').innerHTML=`<div class="msg ok">This backup matches what the bridge already has —
      nothing would change.<div class="hint">${src}</div></div>`;
    return;
  }
  // Named where it bites. A redacted backup on a fresh board leaves no WiFi password and no
  // admin password, and the firmware refuses the second of those outright -- but the WiFi one
  // it will happily accept, leaving a bridge that cannot join anything.
  const noWifiPw=!b.includes_secrets;
  $('rp').innerHTML=`<div class="hint">${src}</div>
    <table><thead><tr><th scope="col">Setting</th><th scope="col">Now</th><th scope="col">After</th></tr></thead><tbody>
    ${(d.changes||[]).map(c=>`<tr><th scope="row">${esc(c.field)}</th><td>${esc(c.before)}</td>
      <td><b>${esc(c.after)}</b></td></tr>`).join('')}</tbody></table>
    <div class="hint">${d.change_count} setting(s) would change.${
      d.reboot_required?' The bridge restarts afterwards.':''}</div>
    ${noWifiPw?`<div class="msg err">This backup carries no passwords, so it cannot supply the
      WiFi password either. Fill the form in above instead, or export a new backup with
      passwords included.</div>`:''}
    <button type="button" onclick="applyRestore()">Apply and restart</button>`;
}

async function applyRestore(){
  $('rp').innerHTML='';
  rmsg('Applying…','');
  const out=await restorePost('');
  if(!out)return;
  rsPending=null;
  $('rm').className='msg ok';
  // Whether it restarts is the firmware's call, not an assumption: a restore that touched only
  // live-applied settings does not reboot, and promising a restart that never comes leaves
  // someone waiting for a bridge that is already back.
  $('rm').innerHTML='Restored '+(out.data.changed_fields||0)+' setting(s). '+
    (out.data.reboot_required
      ? 'The bridge is restarting and joining the network from the backup — this setup network '+
        'disappears. Give it ~30 seconds.'
      : 'No restart was needed, so this setup network is still up.');
  announce($('rm').textContent);
}
</script></body></html>)HTML";

}  // namespace heliograph::web
