#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
#
# Renders the Live tab in headless Chrome and asserts its LAYOUT and its battery semantics.
#
# WHY A BROWSER
#
# The rest of the suite asserts what the page SAYS. Whether a fleet row wraps or the page
# scrolls sideways is a question only a layout engine can answer, so this one boots a real one.
#
# WHAT IT RENDERS
#
# The page as the DEVICE SERVES IT: pulled out of the raw string literal and put through
# tools/build_web.py's stripper, which is what gzips into flash. Rendering the authored source
# instead would leave the one transformation between source and screen untested -- and that
# stripper deletes lines for a living.
#
# The fleet comes from tools/demo_fleet.js: three inverters, one of which never replied. No
# bridge on this desk has that fleet, which is the point.
#
# No browser is installed by this script on purpose. It fails loudly when it cannot find one, so
# a runner image that stops shipping Chrome shows up as a red check rather than as a layout
# check that quietly stopped rendering anything.

import html
import json
import pathlib
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import build_web

ROOT = pathlib.Path(__file__).resolve().parent.parent

# Phone, small tablet, laptop, desktop. The narrow ones are where a row cannot fit and the
# layout has to hold up by wrapping rather than by overflowing. 1000 and 1200 guard the
# opposite failure: something that only misbehaves when there is room to spare.
WIDTHS = (390, 700, 780, 1000, 1200)

# The battery state most scenarios render with.
BATTERY_STATE = "{soc:68,power:-1240}"

# Battery states, and what each must be able to say for itself. Rendered from the same page at
# one width, because these are semantics and not layout.
#
# TWO questions, two answers, and the card must not confuse them. The DIRECTION line says which
# way the charge is heading: up and green gaining, down in the neutral text colour giving back --
# not red, because a battery running the house at night is doing its job. The BAR says how much
# is left, coloured by level alone, and owns the red: a full battery that is charging must not
# draw a red bar.
#
# Direction is carried by an ARROW as well as a colour, so it survives a reader who cannot tell
# the red from the green, and the sign of the number never has to be decoded. Asserting only the
# colour would let a future change drop the arrow and leave the meaning in a hue.
BATTERY_CASES = [
    # (label, soc, power, must contain, must NOT contain)
    # Discharging at a comfortable level: neutral on the line, green on the bar, and no red
    # anywhere -- a battery doing its evening job is not an alarm. The power is said once, on
    # the line, so "W out" under the bar is refused.
    (
        "discharging",
        68,
        -1240,
        ["↓", "var(--mid)", 'title="discharging"', "var(--ok)"],
        [
            "-1240",
            "var(--bad)",
            "W out",
            ">low</span>",
            ">below half</span>",
            "red below",
        ],
    ),
    # Charging while nearly empty: green on the line, red on the bar. The mirror image.
    (
        "charging",
        12,
        1500,
        ["↑", "var(--ok)", 'title="charging"', "var(--bad)", ">low</span>"],
        [],
    ),
    # A trickle that rounds away must not claim a direction next to a zero.
    ("idle", 55, 0.4, ["idle"], ["charging at 0 W", "discharging at 0 W"]),
    # The middle band, so the orange threshold is not left to inspection.
    ("half full", 35, -200, ["var(--warn)", ">below half</span>"], [">low</span>"]),
    # A device reporting power but no state of charge. Asserted on the BAR's own markup, not on
    # the card's text: a whole-card search answers for the direction line too, and would pass or
    # fail for the wrong reason the day that line's colour changes again.
    #
    # The fill is invisible here -- an unknown level draws a rect of zero width, same as a
    # genuine 0% -- and what tells them apart on screen is the em dash where the number goes.
    # Pinned anyway: emitting "critically low" for a value nobody supplied is wrong wherever it
    # ends up, and it stops being invisible the day this bar grows a minimum-width sliver.
    (
        "state of charge unknown",
        "null",
        -1240,
        ['height="8" fill="var(--dim)"'],
        ['height="8" fill="var(--bad)"', ">low</span>", ">below half</span>"],
    ),
    # The mirror image: a state of charge and no power. "idle" or "0 W out" would claim a
    # battery doing nothing, which nobody measured. Unknown power says so and claims no
    # direction: the direction line carries no arrow (the legend below has both, so the card
    # as a whole cannot be searched for one).
    (
        "power unknown",
        55,
        "null",
        ['title="unknown"> power —'],
        ["idle", " W out"],
    ),
]

# Runs after the page has painted. Verdict goes in document.title, which --dump-dom gives back.
#
# Scoped in an IIFE, and not for tidiness: the page has its own top-level say(), and a bare
# `const say` here is a SyntaxError that kills the whole script -- which reports as "the page
# did not run" and points at everything except the collision.
ASSERT_JS = r"""
(function(){
const fail = [];
const say = m => fail.push(m);

// How many LINES an element's text occupies. Not getClientRects().length: an element holding
// several inline children yields one rect per child, so a pill that reads as one line counts as
// two. Rects that overlap vertically are the same line.
function lines(el){
  const rects=[...el.getClientRects()].filter(r=>r.width>0&&r.height>0);
  const rows=[];
  for(const r of rects.sort((a,b)=>a.top-b.top)){
    const row=rows.find(x=>Math.min(x.bottom,r.bottom)-Math.max(x.top,r.top) > r.height*0.5);
    if(row){ row.top=Math.min(row.top,r.top); row.bottom=Math.max(row.bottom,r.bottom); }
    else rows.push({top:r.top,bottom:r.bottom});
  }
  return rows.length;
}

function check(){
  const rows=[...document.querySelectorAll('.fleetrow')];
  if(rows.length!==3){ say('expected 3 fleet rows, rendered '+rows.length); return true; }

  // The one thing that must hold at every width: the page itself may not scroll sideways.
  // Asserted on the document rather than on the strip, because "I have to scroll right to read
  // it" is a property of the page, not of whichever element caused it.
  const over = document.documentElement.scrollWidth - document.documentElement.clientWidth;
  if(over > 1) say('the page scrolls sideways by '+over+'px');

  for(const row of rows){
    // A row may WRAP -- it is a flex container and that is how it survives a phone. What it may
    // not do is break a single value onto two lines, such as "1 840".
    for(const v of row.querySelectorAll('.num b, .name b')){
      if(lines(v)>1) say('a value wraps onto '+lines(v)+' lines: "'+v.textContent.trim()+'"');
    }
    if(row.scrollWidth > row.clientWidth + 1){
      say('a fleet row overflows its own box: '+row.scrollWidth+' > '+row.clientWidth);
    }
  }

  // The inverter that never answered has the most to say and the least to show. It must be
  // marked as such rather than rendered as a row of dashes indistinguishable from a zero.
  const silent=rows.find(r=>r.textContent.includes('Dak achter'));
  if(!silent) say('the never-answering inverter is not on screen');
  else{
    if(!silent.classList.contains('bad')) say('the never-answering inverter is not marked');
    if(!silent.textContent.includes('never answered')){
      say('the never-answering inverter does not say so: "'+silent.textContent.trim().slice(0,60)+'"');
    }
  }

  // The legend carries TWO things: what the arrow means, and that the bar answers a different
  // question.
  // Asserted separately, because dropping either half leaves a card that looks explained.
  const card=[...document.querySelectorAll('.card')].find(c=>c.querySelector('.soc'));
  if(!card) say('no battery card for a fleet that reports one');
  else{
    const legend=card.textContent;
    if(!legend.includes('running on stored sun')){
      say('the battery renders without the legend that explains its arrows');
    }
    if(!legend.includes('level and not the direction')){
      say('the legend does not say the bar colour is the level rather than the direction');
    }
  }
  return true;
}

// The page fetches before it paints. Poll rather than guess a delay: a fixed timeout that is
// slightly too short reports "nothing rendered" for a page that was about to.
let tries=0;
const tick=setInterval(()=>{
  if(document.querySelector('.fleetrow') || ++tries>60){
    clearInterval(tick);
    try{ check(); }catch(e){ say('the assertions threw: '+e.message); }
    document.title = fail.length ? 'LAYOUT-FAIL '+fail.join(' || ') : 'LAYOUT-OK';
  }
}, 25);
})();
"""


# The Inverters tab, which is where the page stops reporting and starts accepting input. These
# are interaction checks, not layout; they live here because this is the only check that runs
# the actual page in a browser.
INVERTERS_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
const done=()=>{document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK'};
let tries=0;
const tick=setInterval(async()=>{
  if(!document.querySelector('.fleetrow') && ++tries<=80) return;
  clearInterval(tick);
  try{
    goTab('inv');
    await new Promise(r=>setTimeout(r,300));

    // The scenarios below set up what is STORED by writing the page's cfg. The page reads the
    // stored rows fresh before every write to them (freshRows), so the stub's GET /config has
    // to answer with that same scenario -- the demo's fixed document would replace it mid-test.
    const demoFetch=window.fetch;
    window.fetch=(u,o)=>String(u)==='/api/v1/config'&&!(o&&o.method&&o.method!=='GET')
      ?Promise.resolve(new Response(JSON.stringify(cfg),{headers:{'Content-Type':'application/json'}}))
      :demoFetch(u,o);

    // 1. "Add one by hand" must send a row the firmware will ACCEPT: not {driver_id:''}, which
    // validate() refuses with "must name a driver".
    let sent=null;
    const realPatch=window.patch;
    window.patch=async b=>{sent=b;return{ok:true,body:{}}};
    const realAlert=window.alert;
    window.alert=()=>{};
    await addExtra();
    window.patch=realPatch; window.alert=realAlert;
    if(!sent||!sent.additional_devices) say('adding a row by hand sent no device list');
    else{
      const row=sent.additional_devices[sent.additional_devices.length-1];
      if(!row.driver_id) say('the new row names no driver, which the firmware refuses outright');
      // And it must not land on an address something else already answers at: two units
      // sharing one destroy each other's replies, and the row would be skipped at boot.
      // Resolved the way the FIRMWARE resolves it: stored option, else the declared default
      // (DriverDescriptor::optionOr). Written out here rather than calling the page's own
      // addressOf(), so that a page which resolves it wrongly cannot agree with itself. Reading
      // stored options only would share that blind spot.
      const addrOf=(driverId,options)=>{
        const drv=((drivers&&drivers.drivers)||[]).find(x=>x.id===driverId)||{};
        const opt=(drv.options||[]).find(o=>o.key==='unit_id'||o.key==='address');
        if(!opt)return '';
        const stored=String((options||{})[opt.key]??'').trim();
        return stored!==''?stored:String(opt.default_value??'').trim();
      };
      const mine=addrOf(row.driver_id,row.options);
      if(mine!==''){
        const others=[[cfg.driver.id,cfg.driver.options],
                      ...sent.additional_devices.slice(0,-1).map(d=>[d.driver_id,d.options])]
          .map(([i,o])=>addrOf(i,o));
        if(others.includes(mine)) say('the new row was given address '+mine+', already in use');
      }
    }

    // 1b. A row that is in the configuration but has not started must be VISIBLE and must
    // offer a way back out. It has no device id, so it gets no ordinary card of its own.
    cfg.additional_devices=[...(cfg.additional_devices||[]),
                            {driver_id:'modbus_profile',label:'',options:{unit_id:'9'}}];
    paintInverters();
    await new Promise(r=>setTimeout(r,100));
    const inv=document.getElementById('inv');
    if(!inv.textContent.includes('starts after a restart')){
      say('a configured row that has not started is nowhere on the page');
    }
    if(![...inv.querySelectorAll('button')].some(b=>b.getAttribute('data-act')==='remove-extra')){
      say('a configured row that has not started offers no way to remove it');
    }

    // 1c. Which rows are pending is decided by DRIVER, not by position. planDevices refuses a
    // row whose driver cannot share a bus and lets later ones through, so counting started
    // devices names the wrong row, and its Remove button would take out a running inverter.
    cfg.additional_devices=[{driver_id:'modbus_profile',label:'Garage',options:{unit_id:'2'}},
                            {driver_id:'eversolar_legacy',label:'Refused',options:{address:'17'}},
                            {driver_id:'modbus_profile',label:'Dak achter',options:{unit_id:'3'}}];
    // What the BRIDGE says started: slots 1 and 3. Slot 2 was refused. Stated here rather than
    // inferred from position.
    devCache['modbus_profile-GW2400ABC'].config_slot=1;
    devCache['modbus_profile-GW3300XYZ'].config_slot=3;
    paintInverters();
    await new Promise(r=>setTimeout(r,150));
    const pend=[...document.querySelectorAll('#inv .card')]
      .filter(c=>c.textContent.includes('starts after a restart'));
    if(pend.length!==1) say('expected one pending row, drew '+pend.length);
    else{
      if(!pend[0].textContent.includes('Refused')){
        say('the pending card names a running inverter: "'+pend[0].querySelector('b').textContent+'"');
      }
      const btn=pend[0].querySelector('button[data-act="remove-extra"]');
      if(!btn||btn.getAttribute('data-val')!=='1'){
        say('the remove button points at the wrong configuration row: '+(btn&&btn.getAttribute('data-val')));
      }
    }

    // 1d. A pending row must be CORRECTABLE, not merely removable: it is the row most likely to
    // be one address or one register map away from working. It gets the same form a running
    // inverter gets, keyed on the configuration slot, which is the only handle a row without a
    // device id has.
    cfg.additional_devices=[{driver_id:'modbus_profile',label:'Garage',options:{profile:'sph_3_6kw',unit_id:'2'}},
                            {driver_id:'eversolar_legacy',label:'Refused',options:{address:'17'}},
                            {driver_id:'modbus_profile',label:'Dak achter',options:{profile:'mic_tl_x',unit_id:'3'}}];
    devCache['modbus_profile-GW2400ABC'].config_slot=1;
    devCache['modbus_profile-GW3300XYZ'].config_slot=3;
    panel=null; devDraft=null; paintInverters();
    await new Promise(r=>setTimeout(r,120));
    const pcard=[...document.querySelectorAll('#inv .card')]
      .find(c=>c.textContent.includes('starts after a restart'));
    const open=pcard&&[...pcard.querySelectorAll('button')]
      .find(b=>b.getAttribute('data-act')==='panel'&&(b.getAttribute('data-val')||'').startsWith('x:'));
    if(!open) say('a pending row offers no way to correct it, only to delete it');
    else{
      open.click();
      await new Promise(r=>setTimeout(r,150));
      const drv=document.getElementById('dv_drv'), lab=document.getElementById('dv_label');
      if(!drv||!lab) say('opening a pending row drew no form');
      else{
        // What is STORED for THAT row -- not the first row's values, which is what a form
        // hanging off a running device would have had to fall back to.
        if(drv.value!=='eversolar_legacy') say('the pending form shows the wrong driver: '+drv.value);
        if(lab.value!=='Refused') say('the pending form shows the wrong name: '+lab.value);
        const addr=document.getElementById('dv_o_address');
        if(!addr) say('the pending form offers no address field');
        else if(addr.value!=='17') say('the pending form shows the wrong address: '+addr.value);

        // And Save must rewrite that slot and leave its siblings exactly as stored.
        lab.value='Corrected';
        let body=null; const rp=window.patch, rf=window.fetch;
        window.patch=async b=>{body=b;return{ok:true,body:{}}};
        // The save reloads the device list, and the stub would answer with its own slots, in
        // which slot 2 is running and the row would stop being pending mid-test. Keep the stub
        // saying what this scenario says: Dak achter runs in slot 3.
        window.fetch=(u,o)=>/\/devices\/modbus_profile-GW3300XYZ$/.test(String(u))
          ?rf(u,o).then(r=>r.json()).then(d=>new Response(JSON.stringify({...d,config_slot:3})))
          :rf(u,o);
        try{
          await saveDevice(2);
          // ...and past the reload it started, which must not wipe the message.
          await new Promise(r=>setTimeout(r,50));
          for(let i=0;i<80&&invBusy;i++) await new Promise(r=>setTimeout(r,25));
        }finally{ window.patch=rp; window.fetch=rf; }
        const dm=document.getElementById('dv_msg');
        if(!dm||dm.classList.contains('hide')||!dm.textContent.includes('Saved'))
          say('saving a pending row left no confirmation on screen');
        const arr=body&&body.additional_devices;
        if(!arr||arr.length!==3) say('saving a pending row did not send the whole device list');
        else{
          if(arr[1].label!=='Corrected') say('the edit landed on row '+arr.findIndex(d=>d.label==='Corrected')+', not row 1');
          if(arr[0].label!=='Garage'||arr[2].label!=='Dak achter') say('saving one row rewrote its siblings');
          if(arr[0].options.profile!=='sph_3_6kw') say('a sibling row lost its stored options');
        }
      }
    }

    // 1e. The form edits the CONFIGURATION, not the running device. Those differ for exactly as
    // long as a saved change is waiting for a restart, which is when someone is most likely to
    // open the card again. Reading identity.driver_id would show the OLD driver, and Save would
    // write it back over the pending change.
    panel=null; devDraft=null;
    const realDriver=cfg.driver;
    cfg.driver={id:'mock',label:'Schuur',options:{unit_id:'4'}};
    togglePanel('s:eversolar_legacy-EU00T112345678');
    await new Promise(r=>setTimeout(r,150));
    const psel=document.getElementById('dv_drv');
    if(!psel) say('the primary settings panel drew no form');
    else if(psel.value!=='mock'){
      say('the form shows the running driver ('+psel.value+') instead of the saved one, so Save would revert the pending change');
    }
    togglePanel(null); cfg.driver=realDriver; devDraft=null;
    await new Promise(r=>setTimeout(r,100));

    // 1h. A driver that polls one device per bridge must be refused HERE, not at the restart.
    // The API stores the row, the page shows it waiting, and the boot after the restart skips
    // it. The page learns this from supports_multiple_devices in the driver list.
    panel=null; devDraft=null;
    const keepDriver=cfg.driver, keepExtras=cfg.additional_devices;
    cfg.driver={id:'solax_x1',label:'Vader',options:{address:'10'}};
    cfg.additional_devices=[];
    let added=null, said=null;
    const rp2=window.patch, ra2=window.alert;
    window.patch=async b=>{added=b;return{ok:true,body:{}}};
    window.alert=m=>{said=m};
    await addExtra();
    window.patch=rp2; window.alert=ra2;
    if(added) say('a second row was added for a driver that polls one device per bridge');
    if(!said||!/one inverter per bridge/i.test(said)) say('adding it was refused without saying why: '+said);

    // And typing one in by hand must be refused for the same reason, with the reason. This is
    // the path the alert cannot cover: an existing row whose driver is changed to an exclusive
    // one and saved.
    const twice=addressProblem({additional_devices:[{driver_id:'solax_x1',options:{address:'11'}}]});
    if(!twice||!/one device per bridge/i.test(twice)){
      say('two rows of a one-per-bridge driver were accepted: '+twice);
    }
    // A single row of it is fine -- it is the SECOND that cannot start. Refusing the first would
    // make the driver unusable altogether.
    cfg.additional_devices=[];
    const once=addressProblem({driver:{id:'solax_x1',options:{address:'10'}},additional_devices:[]});
    if(once) say('one row of a one-per-bridge driver was refused: '+once);
    cfg.driver=keepDriver; cfg.additional_devices=keepExtras;
    panel=null; devDraft=null; paintInverters();
    await new Promise(r=>setTimeout(r,100));

    // 1f. An OPEN PANEL is work in progress. A raw-bus recording runs for thirty seconds and a
    // firmware upload longer, and neither holds focus, so the focus guard alone would let both
    // be rebuilt every few seconds while they run.
    togglePanel('cap');
    await new Promise(r=>setTimeout(r,200));
    const mark=document.createElement('span'); mark.id='panel-probe';
    document.getElementById('inv').appendChild(mark);
    for(let i=0;i<5;i++){ S.totals.ac_power_w=2000+i; paintTick(); await new Promise(r=>setTimeout(r,20)); }
    if(!document.getElementById('panel-probe')) say('the tab was rebuilt under an open panel');
    // And it must resume the moment that panel is closed, or the tab is frozen for good.
    togglePanel('cap');
    await new Promise(r=>setTimeout(r,150));
    const mark2=document.createElement('span'); mark2.id='panel-probe-2';
    document.getElementById('inv').appendChild(mark2);
    // A timer repaint draws only what CHANGED (paintInverters' `timer`), so change something this
    // tab shows; the totals it used to change here are not on it.
    S.bridge.max_devices=(S.bridge.max_devices||8)+1; paintTick();
    await new Promise(r=>setTimeout(r,60));
    if(document.getElementById('panel-probe-2')) say('the tab never repainted again after closing the panel');
    // And the other half: a timer repaint with nothing changed leaves the tab alone.
    const mark3=document.createElement('span'); mark3.id='same-probe';
    document.getElementById('inv').appendChild(mark3);
    paintTick();
    await new Promise(r=>setTimeout(r,60));
    if(!document.getElementById('same-probe')) say('a timer repaint rebuilt the tab with nothing changed');

    // 1g. A refusal must reach the reader from a PENDING card too. That card has no form, so
    // no #dv_msg, and say() begins with `if(!m)return`: without a fallback a 400 shows nothing.
    // The firmware revalidates every remaining row on any change to the array, so a bad value
    // in a SIBLING row refuses the removal of an unrelated one.
    cfg.additional_devices=[...(cfg.additional_devices||[]),
                            {driver_id:'modbus_profile',label:'Pending',options:{unit_id:'9'}}];
    paintInverters();
    await new Promise(r=>setTimeout(r,120));
    let told=null;
    const realAlert2=window.alert, realConfirm=window.confirm, realPatch2=window.patch;
    window.alert=m=>{told=m};
    window.confirm=()=>true;
    window.patch=async()=>({ok:false,status:400,why:'additional_devices[0].options: bad value'});
    await removeExtraAt(cfg.additional_devices.length-1);
    window.alert=realAlert2; window.confirm=realConfirm; window.patch=realPatch2;
    if(!told) say('a refused removal from a pending card said nothing at all');
    else if(!told.includes('bad value')) say('the refusal did not carry the reason: '+told);

    // 2. A control being used must survive the five-second refresh. Every paint replaces the
    // tab's innerHTML, which shuts an open <select>.
    togglePanel('wiz'); wizStep=4; paintInverters();
    await new Promise(r=>setTimeout(r,100));
    const sel=document.querySelector('#wizcard select');
    if(!sel) say('the wizard offers no driver dropdown to choose from');
    else{
      sel.focus();
      paintTick();   // the five-second refresh arriving, not an action
      await new Promise(r=>setTimeout(r,50));
      if(document.querySelector('#wizcard select')!==sel){
        say('a refresh replaced the driver dropdown while it was being used');
      }
      // The other half: the guard must RELEASE. A tab that stops updating once anything was
      // ever touched is a worse bug than the one being fixed.
      //
      // Both guards have to come off: blurring the dropdown leaves the WIZARD open, and an
      // open panel is deliberately left alone, so close that too.
      sel.blur();
      togglePanel('wiz');
      await new Promise(r=>setTimeout(r,50));
      const probe=document.createElement('span'); probe.id='release-probe';
      document.getElementById('inv').appendChild(probe);
      S.bridge.max_devices=(S.bridge.max_devices||8)+1; paintTick();
      await new Promise(r=>setTimeout(r,50));
      if(document.getElementById('release-probe')){
        say('the tab never repainted again after the control was left alone');
      }
    }

    // 3. And it must not release too little. A BUTTON keeps focus after it is clicked, so
    // counting one as "busy" would freeze the Live tab as soon as somebody opened it.
    goTab('live');
    await new Promise(r=>setTimeout(r,200));
    const nav=document.querySelector('nav button[data-t="live"]');
    if(!nav) say('no nav button to test focus against');
    else{
      nav.focus();
      const marker=document.createElement('span');
      $('#live').appendChild(marker);
      // A new reading, so there is something to update: identical markup is left alone by
      // design (setLive), and an unchanged page would pass or fail this for the wrong reason.
      S.totals.ac_power_w=(S.totals.ac_power_w||0)+7;
      paintTick();
      await new Promise(r=>setTimeout(r,50));
      if(marker.isConnected) say('a focused nav button stopped the Live tab from updating');
    }
  }catch(e){ say('the interaction assertions threw: '+e.message); }
  done();
},25);
})();
"""


# A bridge that has just been provisioned: on the network, admin password set, and nothing ever
# said about the RS485 side. The firmware still starts its highest-priority driver, which never
# answers -- so from the poll results alone this is indistinguishable from a miswired bus.
#
# The page must read the CONFIG, not the poll results, and invite rather than accuse with
# wiring causes.
FRESH_BRIDGE_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
let tries=0;
const tick=setInterval(async()=>{
  if(!cfg && ++tries<=80) return;
  clearInterval(tick);
  try{
    if(!neverConfigured()) say('the fresh-bridge stub was not recognised as unconfigured');
    for(const tab of ['live','inv']){
      goTab(tab);
      await new Promise(r=>setTimeout(r,250));
      const body=document.getElementById(tab).textContent;
      if(!body.includes('No inverter set up yet')){
        say(tab+' does not say an inverter still has to be set up');
      }
      // The wiring diagnosis is for a bus somebody has connected. Naming a fault on one that
      // was never wired is the accusation this check exists to stop.
      for(const accusation of ['A and B swapped','Termination in the wrong place','never replied']){
        if(body.includes(accusation)) say(tab+' blames the wiring: "'+accusation+'"');
      }
    }
    // Live must offer a way in rather than a dead headline.
    goTab('live');
    await new Promise(r=>setTimeout(r,250));
    if(!document.querySelector('#live button')) say('Live offers nothing to do next');
    // And the header must not raise an alarm about a bus nobody has connected.
    const chips=document.getElementById('chips');
    if(chips.querySelector('.dot.bad')) say('the header shows a fault on an unconfigured bridge');
  }catch(e){ say('the fresh-bridge assertions threw: '+e.message); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""


# A working bridge whose driver.id was never filled in. "Empty" means the firmware picks the
# highest-priority driver, so somebody who wires up the inverter that driver serves and never
# opens the wizard has exactly this configuration -- and 1850 W on screen.
AUTOPICK_JS = r"""
(function(){
const fail=[];
let tries=0;
const tick=setInterval(async()=>{
  if(!cfg && ++tries<=80) return;
  clearInterval(tick);
  try{
    if(neverConfigured()) fail.push('a producing bridge was called unconfigured');
    goTab('live');
    await new Promise(r=>setTimeout(r,250));
    const live=document.getElementById('live').textContent;
    if(live.includes('No inverter set up yet')) fail.push('Live hides a producing inverter');
    // sp() separates thousands with a THIN SPACE (U+2009), not an ordinary one. Matching on
    // the plain-space form silently found nothing and reported the production as missing.
    if(!live.includes('1\u2009850')) fail.push('Live does not show the production');
  }catch(e){ fail.push('the auto-pick assertions threw: '+e.message); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""


# The Integrations tab reports connection states -- MQTT up or down, how many Modbus clients are
# attached. Those are exactly what somebody opens that tab to look at, so they must be part of
# what the timer repaint compares, or the tab keeps showing what was true a minute ago.
INTEGRATIONS_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
let tries=0;
const tick=setInterval(async()=>{
  if((!cfg||!S) && ++tries<=80) return;
  clearInterval(tick);
  try{
    goTab('int');
    await new Promise(r=>setTimeout(r,400));
    const before=document.getElementById('int').textContent;
    S.bridge.mqtt_connected=false;
    S.bridge.modbus_clients=3;
    paintTick();
    await new Promise(r=>setTimeout(r,80));
    if(document.getElementById('int').textContent===before){
      say('the tab did not notice MQTT dropping or a Modbus client attaching');
    }
    // ...and it still must not rebuild itself for nothing.
    const probe=document.createElement('span'); probe.id='int-probe';
    document.getElementById('int').appendChild(probe);
    paintTick();
    await new Promise(r=>setTimeout(r,80));
    if(!document.getElementById('int-probe')) say('an idle refresh rebuilt the tab anyway');
  }catch(e){ say('the integrations assertions threw: '+e.message); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""


# A save's confirmation is written into the open panel, so the save must not repaint that
# panel afterwards: the repaint replaces the message with a fresh hidden one.
SAVE_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
let tries=0;
const tick=setInterval(async()=>{
  if((!cfg||!S) && ++tries<=80) return;
  clearInterval(tick);
  const rp=window.patch;
  window.patch=async()=>({ok:true,body:{}});
  try{
    for(const [t,p,save,id] of [['int','mqtt',saveMqtt,'mq_msg'],['int','modbus',saveModbus,'mb_msg'],
                                ['bridge','access',saveAccess,'ac_msg']]){
      goTab(t); panel=p; paint();
      await save();
      const m=document.getElementById(id);
      if(!m||m.classList.contains('hide')||!m.textContent.includes('Saved'))
        say('the '+p+' save confirmation was wiped by its own repaint');
    }
  }catch(e){ say('the save assertions threw: '+e.message); }
  finally{ window.patch=rp; panel=null; }
  // The real patch() this time, against a bridge that saved but could not render the result: a
  // 200 carrying only the flag. cfg must not become that body, or the next tab to read
  // cfg.driver.id throws.
  const rf=window.fetch;
  try{
    sessionStorage.setItem('hg_auth',btoa('a:b'));
    let gets=0;
    window.fetch=(u,o)=>{
      if(o&&o.method==='PATCH')
        return Promise.resolve(new Response('{"reboot_required":false}',{status:200}));
      if(u==='/api/v1/config')gets++;
      return rf(u,o);
    };
    const r=await patch({polling:{interval_seconds:10}});
    if(!r.ok) say('a save answered with only reboot_required was reported as failed');
    if(!cfg||!cfg.driver||!cfg.mqtt) say('a save answered with only reboot_required replaced cfg with that answer');
    if(gets!==1) say('expected one GET /api/v1/config after the bare answer, saw '+gets);
    window.fetch=(u,o)=>o&&o.method==='PATCH'
      ?Promise.resolve(new Response('{"reboot_required":false}',{status:200}))
      :Promise.resolve(new Response('{}',{status:500}));
    await patch({polling:{interval_seconds:10}});
    if(!cfg||!cfg.driver) say('cfg was dropped when the config could not be fetched after a bare answer');
  }catch(e){ say('the bare-answer assertions threw: '+e.message); }
  finally{ window.fetch=rf; sessionStorage.removeItem('hg_auth'); }
  // The undo button asks the bridge where the swap would go before it asks the person, and
  // does not swap on an answer that says there is nothing to switch to.
  const rc=window.confirm;
  try{
    sessionStorage.setItem('hg_auth',btoa('a:b'));
    goTab('bridge'); panel=null; paint();
    let posts=[], asked=null, answer=true, preview={}, previewStatus=200;
    window.fetch=(u,o)=>{
      if(!String(u).startsWith('/api/v1/actions/undo-restore')) return rf(u,o);
      posts.push(String(u));
      return Promise.resolve(String(u).includes('dry_run=true')
        ?new Response(JSON.stringify(preview),{status:previewStatus})
        :new Response(JSON.stringify({status:'rolled_back',rebooting:false}),{status:200}));
    };
    window.confirm=t=>{asked=t;return answer};
    const shown=()=>{const m=document.getElementById('bk_msg');return m&&!m.classList.contains('hide')?m.textContent:''};
    const swapped=()=>posts.some(u=>!u.includes('dry_run'));

    preview={same_as_running:true,change_count:0,reboot_required:false,changes:[]};
    await undoRestore();
    if(asked!==null) say('undo asked a question although the undo point is what already runs');
    if(swapped()) say('undo swapped although the undo point is what already runs');
    if(!shown().includes('already running')) say('undo did not say the undo point is what already runs');

    posts=[]; asked=null; answer=false;
    preview={same_as_running:false,change_count:14,reboot_required:true,
      changes:Array.from({length:14},(_,i)=>({field:'f'+i,before:'a'+i,after:i?'b'+i:'x'.repeat(200)}))};
    await undoRestore();
    if(!asked||!asked.includes('f1: a1 → b1')) say('the undo question does not show what would change');
    if(!asked||!asked.includes('and 2 more')) say('the undo question does not say how many changes it left out');
    if(!asked||!asked.includes('restarts')) say('the undo question does not mention the restart');
    if(asked&&asked.includes('x'.repeat(61))) say('the undo question shows a long value uncut');
    if(swapped()) say('undo swapped after the question was declined');

    posts=[]; answer=true;
    await undoRestore();
    if(posts.length!==2||!swapped()) say('undo did not swap after the question was accepted');
    if(!shown().includes('Switched')) say('undo left no confirmation on screen');

    posts=[]; asked=null; answer=false;
    preview={same_as_running:false,change_count:0,reboot_required:false,changes:[]};
    await undoRestore();
    if(!asked||!asked.includes('No setting')) say('undo with nothing to list did not say so');

    // An answer that is not a preview: a bridge that does not know dry_run has already swapped.
    posts=[]; asked=null; answer=true;
    preview={status:'rolled_back',rebooting:false};
    await undoRestore();
    if(asked!==null||swapped()) say('undo went on after an answer that was not a preview');
    if(!shown().includes('Reload')) say('undo did not say to reload after an answer that was not a preview');

    // A preview the bridge could not build must not take the undo with it.
    posts=[]; asked=null; answer=true; previewStatus=500;
    preview={error:{code:'payload_too_large',message:'the undo preview exceeded its bound'}};
    await undoRestore();
    if(!asked||!asked.includes('could not show')) say('a failed preview did not offer the undo anyway');
    if(!swapped()) say('a failed preview blocked the undo');

    // No undo point: the refusal is shown and nothing is asked.
    posts=[]; asked=null; previewStatus=404;
    preview={error:{code:'no_rollback',message:'there is no earlier configuration to go back to'}};
    await undoRestore();
    if(asked!==null||swapped()) say('undo went on although there is no undo point');
    if(!shown().includes('no earlier configuration')) say('undo did not show why there is nothing to undo');
  }catch(e){ say('the undo assertions threw: '+e.message); }
  finally{ window.fetch=rf; window.confirm=rc; sessionStorage.removeItem('hg_auth'); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""

# The chain wizard and the card's button, clicked through against the simulated bus in
# demo_fleet.js. What matters: no write without the confirmation, the row is stored the moment
# the inverter moved, and an inverter whose move is in doubt is neither stored nor written again.
BUS_ADDRESS_JS = r"""
(function(){
const fail=[];const say=m=>fail.push(m);
const bus=window.__demoBus, asked=[];
let yes=true;
window.confirm=t=>{asked.push(t);return yes};
sessionStorage.setItem('hg_auth','x');
const real=window.setTimeout;
window.setTimeout=(f,ms,...a)=>real(f,ms===1000?5:ms,...a);  // the wizard's one-second poll
const until=async(what,f)=>{for(let i=0;i<150;i++){const v=f();if(v)return v;await new Promise(d=>real(d,20))}
  throw new Error('waited in vain for '+what+'; on screen: '+((document.querySelector('#wizcard,#ba_box')||{}).textContent||'').slice(0,160))};
const act=v=>document.querySelector('#inv [data-act="ba"][data-val="'+v+'"]');
const press=async v=>(await until('button '+v,()=>act(v))).click();
const title=t=>until(t,()=>[...document.querySelectorAll('#wizcard h3,#ba_box h3')].some(h=>h.textContent===t));
const rows=()=>cfg.additional_devices;
(async()=>{
  goTab('inv');
  await until('the chain button',()=>{if(panel!=='wiz')togglePanel('wiz');return cfg&&drivers&&baMaps&&(paintInverters(),act('open'))});
  await press('open');
  await until('the register map',()=>document.querySelector('#ba_map')&&document.querySelector('#ba_map').value==='mic_tl_x');

  // Allow control off: looking is allowed, writing is not.
  await press('look');await title('Found one inverter');
  const to=()=>document.querySelector('#ba_to');
  if(to().value!=='4')say('2 and 3 are configured, so 4 is the first free address, not '+to().value);
  await press('write');
  await until('the refusal',()=>document.querySelector('#ba_msg').textContent.includes('Allow control is off'));
  if(asked.length||bus.writes)say('asked or wrote with Allow control off');
  await patch({security:{read_only_mode:false}});paintInverters();

  // An address the configuration uses is refused before anything is asked.
  to().value='3';await press('write');
  await until('the clash',()=>document.querySelector('#ba_msg').textContent.includes('already belongs'));

  // No is no.
  yes=false;to().value='4';await press('write');
  await until('the question',()=>asked.length===1);
  await new Promise(d=>real(d,60));
  for(const w of ['NEW0000001','Old address: 1','New address: 4','not been proven'])
    if(!asked[0].includes(w))say('the confirmation does not say '+w);
  if(bus.writes)say('it wrote after a No');

  yes=true;await press('write');await title('Saved');
  if(bus.writes!==1)say('one change took '+bus.writes+' writes');
  const last=rows()[rows().length-1];
  if(rows().length!==3||last.options.unit_id!=='4'||last.options.profile!=='mic_tl_x')
    say('the moved inverter was not stored: '+JSON.stringify(rows()));

  // The next one: it accepts the write and stays where it is until it is switched off and on.
  bus.at[1]='NEW0000002';bus.force='not_applied';
  await press('again');await press('look');await title('Found one inverter');
  if(to().value!=='5')say('the second inverter was offered '+to().value+', not 5');
  await press('write');await title('Not sure where it is');
  if(rows().length!==3)say('an inverter that did not move was stored');
  await press('verify');await title('Not sure where it is');
  if(bus.writes!==2)say('checking again repeated the write');
  delete bus.at[1];bus.at[5]='NEW0000002';
  await press('verify');await title('Saved');
  if(rows().length!==4||rows()[3].options.unit_id!=='5')say('it was not stored after the power cycle');

  // A page that lost track half-way picks the inverter up again, after looking where it is now --
  // whether the last report is that of the write or of a "Check again".
  bus.force=null;
  for(const [n,action,result] of [[6,'change','moved'],[7,'verify','not_applied']]){
    const serial='NEW000000'+n;
    bus.at[n]=serial;
    bus.report={status:'done',action,profile:'mic_tl_x',from:1,to:n,expected_serial:serial,result,
      written:action==='change',serial};
    delete baRuns.wiz;await baOpen();await title('Not sure where it is');
    // And a save that fails keeps it in sight.
    bus.refuseSave=true;await press('verify');await title('Moved, but not saved');
    bus.refuseSave=false;await press('save');await title('Saved');
    if(rows()[rows().length-1].options.unit_id!==String(n))say('the unfinished '+action+' was not picked up');
  }
  await new Promise(d=>real(d,60));
  if(document.activeElement.id!=='ba_h')say('a new step does not take the focus');
  if(rows().length!==6)say('six extra rows expected, not '+rows().length);

  // A second press while the first is still reading the configuration.
  bus.config.additional_devices=rows().slice(0,2);await freshRows();
  bus.at={1:'NEW0000008',3:'GW3300XYZ'};
  await press('again');await press('look');await title('Found one inverter');
  const n=asked.length;
  to().value='4';act('write').click();to().value='7';act('write').click();
  await title('Saved');
  if(asked.length!==n+1||rows()[2].options.unit_id!=='4')say('a double press changed the address under way');

  // Allow control can be closed from the last screen.
  await press('lock');
  await until('control off',()=>cfg.security.read_only_mode===true);
  await patch({security:{read_only_mode:false}});
  await press('close');

  // The card: only a map that can do it has the button, and the row is changed, not added.
  bus.force=null;
  if(document.querySelector('[data-val="a:0"]')||document.querySelector('[data-val="a:1"]'))
    say('an inverter whose map cannot be readdressed has the button');
  (await until('the card button',()=>document.querySelector('[data-val="a:2"]'))).click();
  await press('look');await title('Found one inverter');
  if(!document.querySelector('#ba_box').textContent.includes('Home Assistant'))say('no warning about the history');
  bus.force='not_applied';to().value='9';await press('write');await title('Not sure where it is');
  // The rows shift, and later the page reloads: the run stays with its own inverter.
  const [garage,dak,extra]=rows();
  bus.config.additional_devices=[dak,garage,extra];await freshRows();panel=null;paintInverters();
  (await until('the moved card',()=>document.querySelector('[data-val="a:1"]'))).click();
  await title('Not sure where it is');
  bus.config.additional_devices=[garage,dak,extra];await freshRows();
  for(const k in baRuns)delete baRuns[k];baLast=bus.report;panel='a:2';paintInverters();
  await title('Not sure where it is');
  bus.at[9]=bus.at[3];delete bus.at[3];bus.force=null;
  await press('verify');await title('Saved');
  if(rows().length!==3||rows()[1].options.unit_id!=='9'||rows()[1].label!=='Dak achter')
    say('the row was not moved in place: '+JSON.stringify(rows()[1]));
  if(document.documentElement.scrollWidth>innerWidth)say('the page scrolls sideways');

  // A bridge nobody configured: the first inverter goes into `driver`, and can be moved there.
  bus.config.driver={id:'',label:'',options:{}};bus.config.additional_devices=[];
  bus.at={1:'NEW0000006'};bus.report={status:'idle',result:'none'};
  S.totals.devices_answering=bus.status.totals.devices_answering=0;
  await freshRows();panel='wiz';delete baRuns.wiz;await baOpen();
  await press('look');await title('Found one inverter');
  if(to().value!=='2')say('the first inverter of all was offered '+to().value+', not 2');
  await press('write');await title('Saved');
  if(cfg.driver.id!=='modbus_profile'||cfg.driver.options.unit_id!=='2'||rows().length)
    say('the first inverter was not stored as the first: '+JSON.stringify([cfg.driver,rows()]));
  await press('close');
  (await until('the first card',()=>document.querySelector('[data-val="a:0"]'))).click();
  await press('look');await title('Found one inverter');
  if(document.querySelector('#ba_box').textContent.includes('Home Assistant'))say('the first inverter keeps its history');
  to().value='6';await press('write');await title('Saved');
  if(cfg.driver.options.unit_id!=='6'||rows().length)say('moving the first inverter went wrong: '+JSON.stringify(cfg.driver));
})().catch(e=>say(e.message)).then(()=>{document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK'});
})();
"""

# The Health tab: counters that tick on every poll, and a log the reader scrolls through.
# Moving the counters must not rebuild the log, or the reader's place in it is lost.
HEALTH_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
let tries=0;
const tick=setInterval(async()=>{
  if((!cfg||!diag) && ++tries<=80) return;
  clearInterval(tick);
  try{
    goTab('health');
    await new Promise(r=>setTimeout(r,400));
    // The four counters are one grid row at this width, so they must start at the same
    // height. A .card+.card stacking margin would push every tile but the first down and
    // leave tile one stretched over the whole row.
    const tiles=[...document.querySelectorAll('.tiles>.card')];
    if(tiles.length!==4) say('expected 4 health tiles, rendered '+tiles.length);
    else{
      const tops=tiles.map(t=>Math.round(t.getBoundingClientRect().top));
      if(Math.max(...tops)-Math.min(...tops)>1) say('the health tiles do not share a top: '+tops.join(','));
    }
    const box=document.querySelector('#logbox');
    if(!box) say('no log box on the Health tab');
    else{
      for(let i=0;i<5;i++){
        // Minutes, not seconds: up() renders 100..104 s as the same "1 m", so an assertion on
        // those would have watched a value that cannot move and called it frozen.
        // Uptime, free memory and the poll totals are drawn from /status (liveDiag), so that
        // is where they move.
        S.bridge=S.bridge||{}; S.bridge.uptime_seconds=60*(i+1); S.bridge.free_heap_bytes=180000+i;
        S.poll_success_total=500+i;
        paintTick();
        await new Promise(r=>setTimeout(r,20));
      }
      if(document.querySelector('#logbox')!==box) say('the log was rebuilt to move a counter');
      // The other half: the counters must still be moving.
      if(!/5 m/.test(document.querySelector('#h_up').textContent)) say('the uptime stopped updating');
      if(!/504/.test(document.querySelector('#h_polls').textContent)) say('the poll counter stopped updating');
    }
  }catch(e){ say('the health assertions threw: '+e.message); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""


# Names and structure, per tab. Everything a sighted reader sees is the same with or without
# them, so nothing else in this file can notice them going missing: a select without a name, an
# inverter's button that does not say which inverter it acts on, a tab with no heading, a title
# that stays "Heliograph" whichever tab is open.
NAMES_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
let tries=0;
const norm=t=>(t||'').replace(/\s+/g,' ').trim();
const nameOf=el=>{
  const l=el.getAttribute('aria-label'); if(l&&l.trim()) return norm(l);
  const by=el.getAttribute('aria-labelledby');
  if(by){const t=by.split(/\s+/).map(i=>{const x=document.getElementById(i);return x?x.textContent:''}).join(' '); if(norm(t)) return norm(t);}
  if(el.id){const lab=document.querySelector('label[for="'+el.id+'"]'); if(lab&&norm(lab.textContent)) return norm(lab.textContent);}
  const wrap=el.closest('label'); if(wrap&&norm(wrap.textContent)) return norm(wrap.textContent);
  return norm(el.textContent);
};
const visible=el=>el.getClientRects().length>0;
const tick=setInterval(async()=>{
  if((!cfg||!S||!diag) && ++tries<=80) return;
  clearInterval(tick);
  try{
    if(document.querySelectorAll('h1').length!==1) say('expected exactly one h1, found '+document.querySelectorAll('h1').length);
    const nav=document.querySelector('nav');
    if(!nav||!nav.getAttribute('aria-label')) say('the nav has no name');
    if(!document.querySelector('a.skip[href="#main"]')||!document.querySelector('main#main')) say('no skip link to the main content');
    if(!document.querySelector('#chips').closest('section,main,aside,[role=region]')) say('the status chips sit outside every landmark');
    for(const t of TABS){
      goTab(t);
      if(t==='bridge') togglePanel('net');
      if(t==='inv') togglePanel('wiz');
      await new Promise(r=>setTimeout(r,500));
      const sec=document.querySelector('#'+t);
      const btn=document.querySelector('nav button[data-t="'+t+'"]');
      const cur=[...document.querySelectorAll('nav button[aria-current]')];
      if(cur.length!==1||cur[0]!==btn||btn.getAttribute('aria-current')!=='page') say(t+': aria-current is not on the active tab alone');
      if(!document.title.startsWith(btn.textContent.trim())) say(t+': the title does not name the tab: '+document.title);
      const h2=document.querySelector('main h2');
      if(!h2||h2.textContent.trim()!==btn.textContent.trim()) say(t+': the tab heading is missing or wrong');
      if(!sec.querySelector('h3')) say(t+': no card heading under the tab heading');
      for(const h of document.querySelectorAll('h1,h2,h3,h4')){
        if(!norm(h.textContent)) say(t+': an empty '+h.tagName.toLowerCase());
      }
      for(const sel of sec.querySelectorAll('select')){
        if(!nameOf(sel)) say(t+': select #'+sel.id+' has no accessible name');
      }
      if(t==='inv'){
        const ol=sec.querySelector('#wizcard ol');
        if(!ol||ol.querySelectorAll('li[aria-current="step"]').length!==1) say('inv: the wizard steps are not a list with one current step');
        // The duplicate check below catches two rows reading alike; this catches every row
        // reading alike in a way that still differs, such as by a count, and so names no one.
        const who=Object.values(devCache).map(d=>d.label).filter(Boolean);
        if(!who.length) say('inv: no inverter to test the per-inverter names on');
        else if(![...sec.querySelectorAll('button[aria-label]')].some(b=>who.some(w=>b.getAttribute('aria-label').endsWith(' of '+w))))
          say('inv: no button names the inverter it acts on');
      }
      const seen={};
      let named=0;
      for(const b of sec.querySelectorAll('button')){
        if(!visible(b)) continue;
        named++;
        const n=nameOf(b);
        if(!n) say(t+': a button without a name');
        else if(seen[n]) say(t+': two buttons are both called "'+n+'"');
        seen[n]=1;
      }
      // Live has links, no buttons; every other tab has buttons, so none seen means none tested.
      if(!named&&t!=='live') say(t+': no visible buttons, so nothing above was tested');
    }
  }catch(e){ say('the names assertions threw: '+e.message); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""


# A repaint replaces innerHTML, and the control that had the keyboard focus goes with it: the
# browser drops the focus to <body> and a keyboard or screen-reader user starts over at the top.
# Each case below is asserted on the control that must hold the focus afterwards -- not merely
# "not body", which a focus thrown onto any random button would also satisfy:
#   opening a panel: the toggle keeps it, now saying it is expanded;
#   closing it with Cancel: it goes back to that toggle, which says it is collapsed;
#   the timer redrawing Live: the link that had it still has it;
#   and the reverse: focus the reader let go of is not pulled back by the next redraw.
FOCUS_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
const tick0=()=>new Promise(r=>setTimeout(r,0));  // the observer runs after the repaint
const where=()=>{const a=document.activeElement;return a===document.body?'body':a.tagName+' '+JSON.stringify(a.textContent.trim().slice(0,30))};
let tries=0;
const tick=setInterval(async()=>{
  if(!cfg && ++tries<=80) return;
  clearInterval(tick);
  try{
    goTab('int');
    await new Promise(r=>setTimeout(r,200));
    const toggle=()=>document.querySelector('[data-act="panel"][data-val="mqtt"]');
    if(!toggle()) say('no MQTT toggle on Integrations');
    else{
      toggle().focus();toggle().click();await tick0();
      if(document.activeElement!==toggle()) say('opening the MQTT panel left the focus on '+where());
      else if(toggle().getAttribute('aria-expanded')!=='true') say('the open MQTT toggle does not say it is expanded');
      const cancel=[...document.querySelectorAll('#int button')].find(b=>b.textContent.trim()==='Cancel');
      if(!cancel) say('no Cancel in the open MQTT panel');
      else{
        cancel.focus();cancel.click();await tick0();
        if(document.activeElement!==toggle()) say('Cancel left the focus on '+where()+', not on the toggle that opened the panel');
        else if(toggle().getAttribute('aria-expanded')!=='false') say('the closed MQTT toggle does not say it is collapsed');
      }
    }
    goTab('live');
    await new Promise(r=>setTimeout(r,200));
    const link=document.querySelector('#live button.link');
    if(!link) say('no link-styled button on Live to hold the focus');
    else{
      link.focus();
      drawn.live=null;paintTick();await tick0();  // force the redraw the timer would do
      const now=document.querySelector('#live button.link');
      if(now===link) say('Live was not redrawn, so this proves nothing');
      else if(document.activeElement!==now) say('the Live redraw left the focus on '+where());
      now.blur();await new Promise(r=>setTimeout(r,20));
      drawn.live=null;paintTick();await tick0();
      if(document.activeElement!==document.body) say('a redraw took the focus back after the reader let go of it: '+where());
    }
  }catch(e){ say('the focus assertions threw: '+e.message); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""


# Settings panels as forms. None of it shows: Enter in a field saving, a hint read with its field,
# and the outcome of the two settings that save on change being announced. So nothing else here
# would notice a panel turned back into a div, or a Cancel button that submits.
FORMS_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
let tries=0;
const wait=ms=>new Promise(r=>setTimeout(r,ms));
const tick=setInterval(async()=>{
  if((!cfg||!S) && ++tries<=80) return;
  clearInterval(tick);
  try{
    goTab('inv');
    for(let i=0;i<40&&!invIds.length;i++) await wait(50);
    const panels=[['inv','bus'],['inv','s:'+invIds[0]],['int','mqtt'],['int','modbus'],['bridge','net'],['bridge','access']];
    let described=0;
    for(const [t,p] of panels){
      goTab(t); togglePanel(p); await wait(300);
      const f=document.querySelector('form[data-form]');
      if(!f){ say(p+': the panel is not a form'); continue; }
      if(!f.noValidate) say(p+': the form validates natively next to its own message');
      // The button Enter clicks: the first one that submits, in tree order.
      const def=f.querySelector('button:not([type]),button[type=submit],input[type=submit]');
      if(!def||def.textContent.trim()!=='Save') say(p+': Enter would press "'+(def?def.textContent.trim():'nothing')+'", not Save');
      for(const b of f.querySelectorAll('button')) if(b!==def&&b.type!=='button') say(p+': "'+b.textContent.trim()+'" submits the form');
      const ev=new Event('submit',{bubbles:true,cancelable:true});
      f.dispatchEvent(ev);
      if(!ev.defaultPrevented) say(p+': submitting would navigate away');
      for(const el of f.querySelectorAll('[aria-describedby]')){
        const h=document.getElementById(el.getAttribute('aria-describedby'));
        if(!h||!h.classList.contains('hint')) say(p+': #'+el.id+' is described by something that is not its hint');
        else described++;
      }
      togglePanel(null); await wait(50);
    }
    if(described<5) say('only '+described+' fields are described by their hint');
    // And the pairing itself, on a field whose hint is right under it.
    goTab('int'); togglePanel('mqtt'); await wait(300);
    const top=document.querySelector('#mq_topic'), next=top&&top.nextElementSibling;
    if(!top||!next||top.getAttribute('aria-describedby')!==next.id) say('#mq_topic is not described by the hint under it');
    togglePanel(null);
    patch=async()=>({ok:false,why:'refused in test'});
    goTab('health'); await wait(300);
    await setLogLevel('trace'); await wait(120);
    if(!/not changed/.test(document.querySelector('#sra').textContent)) say('a refused log level is not announced');
    goTab('bridge'); await wait(300);
    await saveUpdateCheck(false); await wait(120);
    if(!/Could not save/.test(document.querySelector('#sra').textContent)) say('a refused update-check setting is not announced');
    patch=async()=>({ok:true});
    await saveUpdateCheck(true); await wait(120);
    if(!/is on/.test(document.querySelector('#srs').textContent)) say('a saved update-check setting is not announced');
  }catch(e){ say('the forms assertions threw: '+e.message); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""


# A Save that would send something already known to be wrong stops before the request, marks
# the field, ties the message to it and moves the focus there; editing the field clears it. A
# Save waiting for a "— choose —" option stays reachable (aria-disabled, not disabled) and says
# why. The wizard's Confirm is the same, and once the option is chosen it must come back.
ERRORS_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
let tries=0;
const wait=ms=>new Promise(r=>setTimeout(r,ms));
const ids=el=>(el.getAttribute('aria-describedby')||'').split(' ');
const tick=setInterval(async()=>{
  if((!cfg||!S) && ++tries<=80) return;
  clearInterval(tick);
  try{
    // 1. A port out of range: refused before the request, at the field.
    goTab('int'); await wait(300);
    togglePanel('mqtt'); await wait(150);
    let sent=0; const realPatch=window.patch;
    window.patch=async()=>{sent++;return {ok:true,body:{}}};
    const port=document.getElementById('mq_port');
    port.value='99999';
    [...document.querySelectorAll('form[data-form=mqtt] button')].find(b=>b.textContent==='Save').click();
    await wait(50);
    const mm=document.getElementById('mq_msg');
    if(sent) say('a port of 99999 was sent to the bridge');
    if(port.getAttribute('aria-invalid')!=='true') say('the port was not marked invalid');
    if(document.activeElement!==port) say('the focus did not move to the port');
    if(!/between 1 and 65535/.test(mm.textContent)||mm.classList.contains('hide'))
      say('the message did not say the range: '+mm.textContent);
    if(!ids(port).includes('mq_msg')) say('the message is not tied to the port');
    // Enter pressed in the wrong field itself: the focus is already there, so moving it reads
    // nothing, and the message has to be announced instead.
    port.value='0'; document.getElementById('sra').textContent='';
    [...document.querySelectorAll('form[data-form=mqtt] button')].find(b=>b.textContent==='Save').click();
    await wait(80);
    if(!/between 1 and 65535/.test(document.getElementById('sra').textContent))
      say('a refusal while the field already had the focus was not announced');
    if(sent) say('a port of 0 was sent to the bridge');
    port.value='1883'; port.dispatchEvent(new Event('input',{bubbles:true}));
    if(port.hasAttribute('aria-invalid')) say('editing the port did not clear the mark');
    if(ids(port).includes('mq_msg')) say('editing the port left it tied to the old message');
    if(!mm.classList.contains('hide')) say('editing the port left the old message up');
    [...document.querySelectorAll('form[data-form=mqtt] button')].find(b=>b.textContent==='Save').click();
    await wait(50);
    if(sent!==1) say('a valid port was not saved: '+sent);
    window.patch=realPatch;
    togglePanel(null); await wait(50);

    // 2. The wizard's Confirm while the register map is still "— choose —".
    goTab('inv'); await wait(300);
    togglePanel('wiz'); wizStep=4; paintInverters(); await wait(100);
    const drv=document.getElementById('wz_drv');
    drv.value='modbus_profile'; wizRenderOpts(); await wait(50);
    const go=document.getElementById('wz_go'), note=document.getElementById('wz_note');
    const map=document.getElementById('wz_o_profile');
    if(!map) say('the wizard drew no register map select');
    else{
      if(go.disabled) say('Confirm is disabled, so a keyboard user cannot reach it');
      if(go.getAttribute('aria-disabled')!=='true') say('Confirm does not say it is not ready');
      if(note.classList.contains('hide')||!/Register map/.test(note.textContent))
        say('the reason is not shown: '+note.textContent);
      if(!ids(go).includes('wz_note')) say('Confirm is not tied to its reason');
      let confirmed=0; const realConfirm=window.wizConfirm;
      window.wizConfirm=()=>{confirmed++};
      go.click(); await wait(30);
      if(confirmed) say('Confirm ran with the register map unchosen');
      if(document.activeElement!==map) say('the focus did not move to the register map');
      if(map.getAttribute('aria-invalid')!=='true') say('the register map was not marked');
      map.value='mic_tl_x'; map.dispatchEvent(new Event('change',{bubbles:true}));
      if(go.getAttribute('aria-disabled')!=='false') say('Confirm did not come back once a map was chosen');
      if(!note.classList.contains('hide')) say('the reason stayed up after a map was chosen');
      if(ids(go).includes('wz_note')) say('Confirm is still described by a hidden reason');
      // A number the driver bounds: the bus address is 1 to 247.
      const unit=document.getElementById('wz_o_unit_id');
      unit.value='999';
      go.click(); await wait(30);
      if(confirmed) say('Confirm ran with a bus address of 999');
      if(!/between 1 and 247/.test(note.textContent)) say('the address range was not said: '+note.textContent);
      unit.value='3'; unit.dispatchEvent(new Event('input',{bubbles:true}));
      go.click(); await wait(30);
      if(confirmed!==1) say('Confirm did not run once everything was valid');
      window.wizConfirm=realConfirm;
    }

    // 3. The admin password, typed twice on the dashboard as in the setup portal: a typo
    // locks the owner out until a factory reset.
    togglePanel(null); goTab('bridge'); await wait(300);
    togglePanel('access'); await wait(150);
    const pw=document.getElementById('ac_pw'), pw2=document.getElementById('ac_pw2');
    if(!pw2) say('the access panel has no second admin password field');
    else{
      let saved=0, body=null; const realPatch3=window.patch;
      window.patch=async b=>{saved++;body=b;return {ok:true,body:{}}};
      const save=()=>[...document.querySelectorAll('form[data-form=access] button')].find(b=>b.textContent==='Save').click();
      const until=async ok=>{for(let i=0;i<60&&!ok();i++) await wait(25)};
      pw.removeAttribute('readonly'); pw2.removeAttribute('readonly');
      // Both empty keeps the password: the other settings must still save, without one.
      save(); await until(()=>saved);
      if(saved!==1) say('with both password fields empty the access settings did not save');
      else if(body.security&&'admin_password' in body.security) say('an empty password was sent');
      paintBridge(); togglePanel(null); togglePanel('access'); await wait(100);
      const p1=document.getElementById('ac_pw'), p2=document.getElementById('ac_pw2');
      p1.removeAttribute('readonly'); p2.removeAttribute('readonly');
      saved=0; p1.value='correct horse'; p2.value='correct hrose';
      save(); await wait(100);
      if(saved) say('two different admin passwords were sent');
      if(document.activeElement!==p2) say('the focus did not move to the second password');
      if(!/do not match/.test(document.getElementById('ac_msg').textContent)) say('the mismatch was not said');
      // Fixed from the FIRST field: the second must not stay marked.
      p1.value='correct hrose'; p1.dispatchEvent(new Event('input',{bubbles:true}));
      if(p2.getAttribute('aria-invalid')==='true') say('fixing the first password left the second marked');
      save(); await until(()=>saved);
      if(saved!==1) say('matching admin passwords were not saved: '+saved);
      else if(!body.security||body.security.admin_password!=='correct hrose') say('the wrong password was sent');
      window.patch=realPatch3;
    }

    // 4. A sign-in that opens says which button asked for it, and a cancel says nothing happened.
    sessionStorage.removeItem('hg_auth');
    togglePanel(null); goTab('inv'); await wait(300);
    panel='wiz'; wizStep=1; paintInverters(); await wait(50);
    const quick=[...document.querySelectorAll('#inv button')].find(b=>b.textContent==='Run quick discovery');
    if(!quick) say('the wizard has no Run quick discovery button');
    else{
      quick.click(); await wait(50);
      const dlg=document.getElementById('authdlg');
      if(!dlg.open) say('discovery without a session did not ask to sign in');
      else{
        const why=document.getElementById('authwhy');
        if(!why||!/Run quick discovery/.test(why.textContent)) say('the sign-in does not name what asked'+(why?': '+why.textContent:''));
        if(document.getElementById('authttl').textContent!=='Sign in as admin') say('the sign-in title is not the one name');
        dlg.close('cancel'); await wait(50);
        // Headless Chrome under --virtual-time-budget never delivers a dialog's close event
        // (measured: the wizard stayed on step 2 until it was dispatched by hand). A browser
        // does deliver it, and then the wizard has left step 2 and this does nothing.
        if(wizStep===2) dlg.dispatchEvent(new Event('close'));
        const said=()=>{const m=document.getElementById('wz_msg');return m&&/Sign-in cancelled/.test(m.textContent)};
        for(let i=0;i<60&&!said();i++) await wait(25);
        const m=document.getElementById('wz_msg');
        if(!m||!/Sign-in cancelled/.test(m.textContent)) say('a cancelled sign-in in the wizard said nothing');
      }
    }
  }catch(e){ say('the error assertions threw: '+e.message); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""


# A state shown only as a colour is lost to anyone who cannot tell the colours apart, and to a
# screen reader, which reads an empty dot as nothing. Each state the header, the fleet rows and
# the tab bar show must also be there as a word or a shape.
STATUS_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
let tries=0;
const tick=setInterval(async()=>{
  if((!cfg||!S) && ++tries<=80) return;
  clearInterval(tick);
  const wait=ms=>new Promise(r=>setTimeout(r,ms));
  try{
    // The active tab: not the background alone, which is white on #fafafa in the light theme.
    goTab('live'); await wait(200);
    const on=document.querySelector('nav button[aria-current=page]');
    const cs=on&&getComputedStyle(on);
    if(!on) say('no tab carries aria-current');
    else{
      if(Number(cs.fontWeight)<600) say('the active tab is not heavier: '+cs.fontWeight);
      if(!/inset/.test(cs.boxShadow)) say('the active tab has no underline: '+cs.boxShadow);
    }
    // An inverter that stopped answering, as the firmware reports it: offline, data invalid AND
    // stale, all three at once. Stale alone was what the row and the card said.
    const row=S.devices.find(f=>f.last_successful_poll_seconds_ago!=null);
    row.online=false; row.data_valid=false; row.data_stale=true; row.last_ac_power_w=900;
    paintTick(); await wait(120);
    if(!/not answering — last reply/.test(document.getElementById('live').textContent))
      say('a fleet row that stopped answering did not say so');
    // The Inverters tab fetches its device detail when it opens, so mutate it after that.
    goTab('inv'); await wait(800);
    const dev=devCache[row.id];
    if(!dev) say('no device detail cached for '+row.id);
    else{
      dev.online=false; dev.data_valid=false; dev.data_stale=true;
      paintInverters();
      if(!/not answering — last reply/.test(document.getElementById('inv').textContent))
        say('an inverter card that stopped answering did not say so');
    }
    goTab('live'); await wait(200);
    // Modbus that is not listening says off, like MQTT does.
    S.bridge.modbus_listening=false; paintChrome();
    if(!/Modbus TCP off/.test(document.getElementById('chips').textContent))
      say('the Modbus chip did not say off: '+document.getElementById('chips').textContent);
    // One inverter: the chip is the only place its state is shown, and it said "Inverter"
    // in both colours.
    S.devices=[row]; S.totals.devices_polled=1; S.bridge.devices_configured=1;
    row.last_ac_power_w=null;
    S.device.online=false; paintChrome();
    const chips=()=>document.getElementById('chips').textContent;
    if(!/Inverter not answering/.test(chips())) say('single inverter offline: '+chips());
    S.device.online=true; row.online=true; paintChrome();
    if(!/Inverter online/.test(chips())) say('single inverter online: '+chips());
  }catch(e){ say('the status assertions threw: '+e.message); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""


# 400 % zoom of a 1280 by 1024 desktop: a viewport of 320 by 256. The widths above prove that
# nothing scrolls sideways; this is the two things that fit and still hid: tabs past the end of a
# row that scrolled, and the sign-in window's buttons under its bottom edge.
ZOOM_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
let tries=0;
const tick=setInterval(async()=>{
  if((!cfg||!S) && ++tries<=80) return;
  clearInterval(tick);
  try{
    if(innerWidth!==320||innerHeight!==256) say('the viewport is '+innerWidth+' by '+innerHeight+', not 320 by 256');
    for(const b of document.querySelectorAll('nav button')){
      const r=b.getBoundingClientRect();
      if(r.left<0||r.right>innerWidth) say('the '+b.textContent+' tab is outside the window');
    }
    askAuth(false);
    await new Promise(r=>setTimeout(r,200));
    const d=document.querySelector('#authdlg'), box=d.getBoundingClientRect();
    for(const b of d.querySelectorAll('button')){
      const r=b.getBoundingClientRect();
      if(r.bottom>Math.min(box.bottom,innerHeight)+0.5) say('"'+b.textContent+'" is under the edge of the sign-in window: '+Math.round(r.bottom)+' of '+Math.round(box.bottom)+' in '+innerWidth+'x'+innerHeight);
    }
    d.close('cancel');
  }catch(e){ say('the zoom assertions threw: '+e.message); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""


# The Bridge tab, which is all configuration and two readouts that move on their own. Nothing
# there needs rebuilding when the clock ticks -- and rebuilding it cost a ticked "include
# passwords" box and a chosen backup file every few seconds, because innerHTML replaces the
# elements underneath it and takes everything not in cfg with them.
BRIDGE_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
let tries=0;
const tick=setInterval(async()=>{
  if((!cfg||!S) && ++tries<=80) return;
  clearInterval(tick);
  try{
    goTab('bridge');
    await new Promise(r=>setTimeout(r,400));
    const box=document.querySelector('#bk_sec');
    if(!box){ say('no include-passwords checkbox to test'); }
    else{
      box.checked=true;
      box.blur();                       // not focused: the focus guard must not be what saves it
      const clockBefore=document.querySelector('#bridge_clock').textContent;
      for(let i=0;i<6;i++){
        S.bridge.time='2026-07-29 10:0'+i+':0'+i;
        S.bridge.wifi_rssi_dbm=-54-i;
        paintTick();
        await new Promise(r=>setTimeout(r,20));
      }
      if(document.querySelector('#bk_sec')!==box) say('the tab was rebuilt while only the clock moved');
      if(!box.checked) say('the ticked box was reset by a repaint');
      // ...and the data must still be live. A tab that never updates is the other failure.
      if(document.querySelector('#bridge_clock').textContent===clockBefore){
        say('the clock stopped updating');
      }
      if(!document.querySelector('#bridge_wifi').textContent.includes('-59')){
        say('the signal strength stopped updating');
      }
    }
  }catch(e){ say('the bridge assertions threw: '+e.message); }
  document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';
},25);
})();
"""


# Both clipboard paths, because only one of them ever runs on a device. navigator.clipboard does
# not exist outside a secure context, and the only non-HTTPS origin browsers count as one is
# localhost -- never a LAN address. So on every bridge, reached by IP over plain HTTP, the API
# path is unavailable and the selection fallback IS the feature, while the API path is the one
# that works on a developer's desk.
def _copy_repeat_js() -> str:
    """Click twice, then wait out the restore and read the label."""
    return (
        "(function(){\n"
        "const fail=[];const say=m=>fail.push(m);\n"
        "Object.defineProperty(navigator,'clipboard',{configurable:true,value:undefined});\n"
        "document.execCommand=()=>true;\n"
        "setTimeout(()=>{\n"
        "  let btn=null;\n"
        "  for(const name of TABS){goTab(name);\n"
        "    btn=[...document.querySelectorAll('button')]"
        ".find(x=>x.textContent.trim()==='Copy as text');\n"
        "    if(btn)break;}\n"
        "  if(!btn){document.title='LAYOUT-FAIL no Copy as text button on any tab';return}\n"
        "  btn.click();btn.click();\n"
        "  setTimeout(()=>{\n"
        "    const now=btn.textContent.trim();\n"
        "    if(now!=='Copy as text')"
        "say('after two clicks the button settled on '+JSON.stringify(now));\n"
        "    document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';\n"
        "  },2300);\n"
        "},300);})();"
    )


def copy_js(case: str) -> str:
    """One of the worlds the two copy buttons land in. Only some of them are real browsers.

    "https"    the developer's desk: clipboard API present and usable.
    "http"     every bridge: navigator.clipboard is not exposed outside a secure context, and
               the only non-HTTPS origin that counts as one is localhost, never a LAN address.
    "denied"   a secure context that refuses the write, as Chrome does when the document is not
               focused. The only path that reaches the promise's rejection handler.
    "shim"     something assigned navigator.clipboard on an insecure origin and its writeText
               throws, as a polyfill or an extension can. Not a browser; the only world that
               reaches the try in copyText, and the reason that try exists.
    "noexec"   the fallback runs and execCommand returns false.
    "throws"   the fallback runs and execCommand throws, as it can in a sandboxed frame.
    "repeat"   plain HTTP, clicked twice inside the two seconds before the label is restored.
               Asserted after the restore has run, so it costs a slower render than the rest.

    Three invariants hold in every world: nothing is left behind in the DOM, the caret is not
    abandoned in the scratch textarea, and both buttons respond rather than only the one a
    test happens to click.
    """
    # Which clipboard stub is installed IS the world: the API being present is what a secure
    # context means, and the page reads nothing else to decide.
    if case == "https":
        clipboard = "value:{writeText:t=>{api.push(t.length);return Promise.resolve()}}"
    elif case == "denied":
        clipboard = (
            "value:{writeText:t=>{api.push(t.length);"
            "return Promise.reject(new Error('refused'))}}"
        )
    elif case == "shim":
        # Synchronously, not a rejected promise. A shim returning a value with no .then throws
        # in the same place for the same reason, so one world covers both.
        clipboard = "value:{writeText:t=>{api.push(t.length);throw new Error('shim')}}"
    else:  # http, noexec, throws: no API at all, as on every bridge
        clipboard = "value:undefined"
    if case == "throws":
        settle = "throw new Error('blocked')"
    elif case == "noexec":
        settle = "return false"
    else:
        settle = "return true"
    # A fallback that forgets to select anything would still "succeed" against a stub that
    # ignores the selection, so the stub records what was selected when it was called.
    stub = (
        "document.execCommand=c=>{exec.push(c);const a=document.activeElement;"
        "sel.push(a?a.tagName+':'+((a.selectionEnd|0)-(a.selectionStart|0)):'none');"
        f"{settle}}};"
    )
    worked = case not in ("noexec", "throws")
    label = "Copied" if worked else "Could not copy — select it by hand"
    if case == "repeat":
        # Long after the restore timer, so the subject is the label it settles on.
        return _copy_repeat_js()
    checks = [
        f"if(btn.textContent.trim()!=={label!r})"
        "say('Copy as text reported '+JSON.stringify(btn.textContent.trim()));",
        f"if(other&&other.textContent.trim()!=={label!r})"
        "say('Copy for an issue reported '+JSON.stringify(other.textContent.trim()));",
        # The scratch textarea is removed, and the caret is not left sitting in it.
        "if(document.querySelectorAll('textarea').length!==before)"
        "say('a textarea was left behind: '+before+' -> '"
        "+document.querySelectorAll('textarea').length);",
        "if(document.activeElement&&document.activeElement.tagName==='TEXTAREA')"
        "say('the caret was abandoned in the scratch textarea');",
        # Focus was parked on a known element before the click. Removing the textarea alone
        # sends focus to body, so only an element to come BACK to can tell a restore from its
        # absence; a programmatic click does not move focus by itself.
        "if(document.activeElement!==parked)"
        "say('focus was not given back, it sits on '"
        "+(document.activeElement?document.activeElement.tagName:'nothing'));",
    ]
    if case == "https":
        checks += [
            "if(api.length===0)say('a secure context stopped using the clipboard API');",
            "if(exec.length)say('a secure context fell back to execCommand: '+exec);",
        ]
    elif case == "denied":
        checks += [
            "if(api.length===0)say('the clipboard API was not tried first');",
            "if(!exec.includes('copy'))"
            "say('a refused write did not fall back: '+JSON.stringify(exec));",
        ]
    else:
        checks += [
            "if(!exec.includes('copy'))"
            "say('no fallback was attempted: '+JSON.stringify(exec));",
            "if(!/^TEXTAREA:[1-9]/.test(sel[0]||''))"
            "say('nothing was selected to copy: '+JSON.stringify(sel));",
        ]
        if case == "shim":
            checks.append(
                "if(api.length===0)say('the shim was never called, so the try was not entered');"
            )
        else:
            checks.append(
                "if(api.length)say('the clipboard API was reached with none exposed');"
            )
    return (
        "(function(){\n"
        "const fail=[];const say=m=>fail.push(m);"
        "const api=[];const exec=[];const sel=[];\n"
        # Declared out here, not in the try: the assertions run in a later tick and a
        # block-scoped binding is not visible from there.
        "let btn=null;let other=null;let before=0;let parked=null;\n"
        "Object.defineProperty(navigator,'clipboard',{configurable:true,"
        + clipboard
        + "});\n"
        + stub
        + "\nconst pick=label=>{for(const name of TABS){goTab(name);\n"
        "  const b=[...document.querySelectorAll('button')]"
        ".find(x=>x.textContent.trim()===label);\n"
        "  if(b)return b;} return null;};\n"
        "setTimeout(()=>{\n"
        "  try{\n"
        "    btn=pick('Copy as text');other=pick('Copy for an issue');\n"
        "    if(!btn)say('no Copy as text button on any tab');\n"
        "    if(!other)say('no Copy for an issue button on any tab');\n"
        "    before=document.querySelectorAll('textarea').length;\n"
        "    parked=document.querySelector('nav button');if(parked)parked.focus();\n"
        "    if(btn)btn.click();\n"
        "    if(other)other.click();\n"
        "  }catch(e){say('the copy assertions threw: '+e.message);}\n"
        # One tick after the click, not straight after it. A refused clipboard write falls back
        # from the promise's rejection handler, which is a microtask, so asserting synchronously
        # saw exec=[] and called a working fallback broken.
        "  setTimeout(()=>{\n"
        "    try{ if(btn){" + "".join(checks) + "} }\n"
        "    catch(e){say('the copy assertions threw: '+e.message);}\n"
        "    document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';\n"
        "  },50);\n"
        "},400);})();"
    )


def build_page(stripped: str, stub: str, battery: str, extra_js: str) -> str:
    """The served page with the stub attached, and the assertions after it.

    The battery override goes in ahead of the stub so the stub reads it; both go ahead of the
    page's own script, for the reason build_web.inject_before_script explains. The assertions
    go LAST, after the page has defined everything they inspect.
    """
    page = build_web.inject_before_script(
        stripped, f"window.__demoBattery={battery};", stub
    )
    return page.replace("</body>", f"<script>{extra_js}</script></body>", 1)


def framed(page: str, width: int, height: int) -> str:
    """The page in an iframe of exactly width by height, its verdict copied to the top title.

    Headless Chrome will not make a window narrower than 500 px, so a viewport of 320 by 256
    -- a desktop at 400 % zoom -- exists only inside a frame.
    """
    doc = html.escape(page, quote=True)
    return (
        "<!DOCTYPE html><html><head><title></title></head><body style=margin:0>"
        f'<iframe style="border:0;width:{width}px;height:{height}px" srcdoc="{doc}"></iframe>'
        "<script>setInterval(()=>{const t=frames[0].document.title;"
        "if(t.startsWith('LAYOUT-'))document.title=t},25)</script></body></html>"
    )


def render(chrome: str, page: str, width: int, scratch: str, tag: str) -> str:
    path = pathlib.Path(scratch) / f"page-{tag}.html"
    path.write_text(page, encoding="utf-8")
    result = subprocess.run(
        [
            chrome,
            "--headless",
            "--disable-gpu",
            "--no-sandbox",
            f"--window-size={width},900",
            "--virtual-time-budget=6000",
            "--dump-dom",
            path.as_uri(),
        ],
        capture_output=True,
        text=True,
        timeout=120,
        check=False,
    )
    verdict = re.search(r"<title>(LAYOUT-[^<]*)</title>", result.stdout)
    return verdict.group(1) if verdict else ""


def report(label: str, verdict: str) -> int:
    if verdict.startswith("LAYOUT-OK"):
        print(f"{label}: OK")
        return 0
    print(f"{label}: FAIL")
    if not verdict:
        print("  no verdict; the page did not run")
        return 1
    for problem in verdict.removeprefix("LAYOUT-FAIL ").split(" || "):
        print("  " + problem)
    return 1


# A serial number is bytes off the RS485 bus, and the only filter on them is "printable ASCII"
# -- which includes the apostrophe. An id interpolated into an inline handler such as
# onclick="togglePanel('m:${esc(id)}')" is not saved by esc(): the browser HTML-decodes an
# attribute value before compiling the handler, so &#39; is an apostrophe again by the time it
# runs. A device reporting the serial below could close the string and run what followed, in the
# admin's authenticated session, where sessionStorage holds the Basic-auth token.
#
# BOTH halves are asserted, because either alone passes for the wrong reason: the payload must
# not run, AND the button must still open its panel. Escaping harder satisfies the first and
# breaks the second; removing the button satisfies both and ships a dead dashboard.
HOSTILE_SERIAL = "x');window.__pwned=1;//"

HOSTILE_SERIAL_JS = r"""
(function(){
const fail=[];
const say=m=>fail.push(m);
const done=()=>{document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK'};
// Injected from HOSTILE_SERIAL, never spelled again. Review defeated the whole check by
// changing one character of the fixture: the DOM scan probed a SEPARATE hardcoded literal,
// so the two drifted apart and a live reintroduced XSS passed with RESULT: PASS. Two copies
// of one string is one copy too many when a mismatch fails silent.
const PAYLOAD=__PAYLOAD__;
let tries=0;
// The per-device cards live on the Inverters tab, so this has to go there first -- and wait for
// loadInverters() to have filled the caches the cards render from.
const tick=setInterval(()=>{
  if(typeof goTab==='function' && tab!=='inv') goTab('inv');
  let b=document.querySelector('[data-act="panel"][data-val^="m:"]');
  if(!b && ++tries<=120) return;
  clearInterval(tick);
  try{
    if(!b){say('no readings button rendered at all');done();return}
    if(window.__pwned){say('the payload ran while the page was rendering');done();return}
    // The defence that does not depend on how the source was written. A shape check in
    // check_web_js.py can always be evaded by building the same string another way; this
    // asks the RENDERED page whether any handler attribute ended up carrying bus bytes.
    const scan=where=>{
      for(const el of document.querySelectorAll('*')){
        for(const a of el.attributes){
          if(/^on/i.test(a.name) && a.value.indexOf(PAYLOAD)>=0)
            say('a rendered '+a.name+' attribute on '+where+' carries the device serial: '
                +a.value.slice(0,60));
        }
      }
    };
    // Every tab, not just this one. drawTab() paints only the active section, so a scan that
    // stays on Inverters never sees what Live, Integrations, Health or Bridge render. None of
    // them puts a device id in a handler today; the point is that a regression there would
    // otherwise be invisible to the one check built to catch exactly that.
    for(const t of ['live','inv','int','health','bridge']){
      try{goTab(t)}catch(e){say('goTab('+t+') threw: '+e.message);continue}
      scan(t);
    }
    goTab('inv');
    // The sweep repaints, so the button captured before it is detached and a click on it
    // never reaches the delegated listener on document. Re-query after the last repaint.
    b=document.querySelector('[data-act="panel"][data-val^="m:"]');
    if(!b){say('the readings button did not survive the tab sweep');done();return}
    const want=b.getAttribute('data-val');
    // If the fixture ever stops carrying the payload this whole check is vacuous, so it says so
    // rather than passing quietly.
    if(want.indexOf(PAYLOAD)<0){say('the fixture lost its payload, so nothing was tested: '+want);done();return}
    b.click();
    setTimeout(()=>{
      if(window.__pwned) say('the payload ran when the readings button was clicked');
      if(panel!==want) say('the readings button did not open its panel: panel='+panel);
      // The settings button carries the identical payload and was equally exploitable, so a
      // regression reintroduced in only that path must not pass here either.
      const sb=document.querySelector('[data-act="panel"][data-val^="s:"]');
      if(!sb){say('no settings button rendered');done();return}
      sb.click();
      setTimeout(()=>{
        if(window.__pwned) say('the payload ran when the settings button was clicked');
        if(panel!==sb.getAttribute('data-val')) say('the settings button did not open its panel');
        done();
      },250);
    },250);
  }catch(e){say('threw: '+e.message);done()}
},25);})();
"""


def main() -> int:
    stripped = build_web.served_page()
    stub = (ROOT / "tools" / "demo_fleet.js").read_text(encoding="utf-8")

    chrome = build_web.find_chrome()
    if chrome is None:
        print("dashboard layout: FAIL (no Chrome/Chromium on PATH to render with)")
        return 1

    status = 0
    with tempfile.TemporaryDirectory(prefix="heliograph-layout-") as scratch:
        page = build_page(stripped, stub, BATTERY_STATE, ASSERT_JS)
        for width in WIDTHS:
            verdict = render(chrome, page, width, scratch, str(width))
            status |= report(f"dashboard layout @{width}px", verdict)

        for label, soc, power, wanted, unwanted in BATTERY_CASES:
            # The DOM itself is the subject here, so the assertions read it as text rather than
            # measuring it. Rendered at one comfortable width: these are semantics, and running
            # them at five widths would only make a failure five times as loud.
            js = (
                "(function(){\n"
                "const fail=[];const say=m=>fail.push(m);\n"
                "let tries=0;const tick=setInterval(()=>{\n"
                "  if(document.querySelector('.soc')||++tries>60){clearInterval(tick);\n"
                "    const c=[...document.querySelectorAll('.card')].find(x=>x.querySelector('.soc'));\n"
                "    const h=c?c.innerHTML:'';\n"
                "    if(!c)say('no battery card rendered');\n"
                f"    for(const w of {wanted!r}) if(!h.includes(w)) say('missing: '+w);\n"
                f"    for(const w of {unwanted!r}) if(h.includes(w)) say('present but must not be: '+w);\n"
                "    document.title=fail.length?'LAYOUT-FAIL '+fail.join(' || '):'LAYOUT-OK';}\n"
                "},25);})();"
            )
            page = build_page(stripped, stub, f"{{soc:{soc},power:{power}}}", js)
            verdict = render(chrome, page, 1000, scratch, label)
            status |= report(f"battery {label}", verdict)

        # The tab that takes input rather than only showing it.
        page = build_page(stripped, stub, BATTERY_STATE, INVERTERS_JS)
        verdict = render(chrome, page, 1000, scratch, "inverters")
        status |= report("inverters tab interaction", verdict)

        # And the state every owner passes through exactly once, on a different stub: a bridge
        # that has just been provisioned and has never been told what it is wired to.
        fresh = (ROOT / "tools" / "fresh_bridge.js").read_text(encoding="utf-8")
        page = build_web.inject_before_script(stripped, fresh)
        page = page.replace("</body>", f"<script>{FRESH_BRIDGE_JS}</script></body>", 1)
        verdict = render(chrome, page, 1000, scratch, "fresh")
        status |= report("first run, nothing configured", verdict)

        # The mirror image: driver.id is equally empty here, but the inverter it auto-picked is
        # answering, so the config alone cannot decide.
        auto = (ROOT / "tools" / "autopick_bridge.js").read_text(encoding="utf-8")
        page = build_web.inject_before_script(stripped, auto)
        page = page.replace("</body>", f"<script>{AUTOPICK_JS}</script></body>", 1)
        verdict = render(chrome, page, 1000, scratch, "autopick")
        status |= report("auto-picked driver, answering", verdict)

        # Data keeps moving; the page around it does not get rebuilt.
        page = build_page(stripped, stub, BATTERY_STATE, BRIDGE_JS)
        verdict = render(chrome, page, 1000, scratch, "bridge")
        status |= report("bridge tab keeps what you typed", verdict)

        page = build_page(stripped, stub, BATTERY_STATE, FOCUS_JS)
        verdict = render(chrome, page, 1000, scratch, "focus")
        status |= report("a repaint keeps the keyboard focus", verdict)

        page = build_page(stripped, stub, BATTERY_STATE, BUS_ADDRESS_JS)
        for width in (390, 1000):
            verdict = render(chrome, page, width, scratch, f"bus-{width}")
            status |= report(
                f"bus addresses, one inverter at a time @{width}px", verdict
            )

        page = build_page(stripped, stub, BATTERY_STATE, HEALTH_JS)
        verdict = render(chrome, page, 1000, scratch, "health")
        status |= report("health keeps your place in the log", verdict)

        page = build_page(stripped, stub, BATTERY_STATE, NAMES_JS)
        verdict = render(chrome, page, 1000, scratch, "names")
        status |= report("every tab has headings, names and a current marker", verdict)

        page = build_page(stripped, stub, BATTERY_STATE, INTEGRATIONS_JS)
        verdict = render(chrome, page, 1000, scratch, "int")
        status |= report("integrations still reports what changed", verdict)

        page = build_page(stripped, stub, BATTERY_STATE, FORMS_JS)
        verdict = render(chrome, page, 1000, scratch, "forms")
        status |= report("settings panels are forms that say what they did", verdict)

        page = build_page(stripped, stub, BATTERY_STATE, ERRORS_JS)
        verdict = render(chrome, page, 1000, scratch, "errors")
        status |= report("a save that cannot work says which field and why", verdict)

        page = build_page(stripped, stub, BATTERY_STATE, STATUS_JS)
        verdict = render(chrome, page, 1000, scratch, "status")
        status |= report("states are said in words, not only in colour", verdict)

        page = build_page(stripped, stub, BATTERY_STATE, ZOOM_JS)
        verdict = render(chrome, framed(page, 320, 256), 1000, scratch, "zoom")
        status |= report(
            "at 400 % zoom every tab and the sign-in buttons are in view", verdict
        )

        page = build_page(stripped, stub, BATTERY_STATE, SAVE_JS)
        verdict = render(chrome, page, 1000, scratch, "save")
        status |= report("a save still says it saved", verdict)

        for case, label in (
            ("http", "plain HTTP, no clipboard API"),
            ("https", "a secure context"),
            ("denied", "a secure context that refuses the write"),
            ("noexec", "plain HTTP where the copy returns false"),
            ("throws", "plain HTTP where the copy throws"),
            ("shim", "a clipboard shim whose writeText throws"),
            ("repeat", "plain HTTP, clicked twice in quick succession"),
        ):
            page = build_page(stripped, stub, BATTERY_STATE, copy_js(case))
            verdict = render(chrome, page, 1000, scratch, f"copy-{case}")
            status |= report(f"copy buttons work on {label}", verdict)

        # The one device on this fleet whose id came off the bus rather than out of a config.
        hostile = stub.replace(
            "'eversolar_legacy-EU00T112345678'",
            '"eversolar_legacy-' + HOSTILE_SERIAL + '"',
        ).replace("'EU00T112345678'", '"' + HOSTILE_SERIAL + '"')
        if "__pwned" not in hostile:
            print(
                "hostile serial: FAIL (the stub no longer carries the id this substitutes)"
            )
            status |= 1
        else:
            js = HOSTILE_SERIAL_JS.replace("__PAYLOAD__", json.dumps(HOSTILE_SERIAL))
            page = build_page(stripped, hostile, BATTERY_STATE, js)
            verdict = render(chrome, page, 1000, scratch, "hostile")
            status |= report("a hostile serial number cannot run script", verdict)

    # A verdict, as in check_web_js.py: a failing check prints its own FAIL line and then the
    # failure detail, and every check AFTER it prints OK, so any tail of this output reads as
    # green. That happened here once.
    print(f"RESULT: {'PASS' if status == 0 else 'FAIL'}")
    return status


if __name__ == "__main__":
    sys.exit(main())
