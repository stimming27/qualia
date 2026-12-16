function markerFor(start,end){
 return arrangement.find(item=>item.start===start&&item.end===end);
}
function stamp(seconds){
 const fraction=Math.round((seconds-Math.floor(seconds))*100);
 return timecode(seconds)+(fraction?'.'+String(fraction).padStart(2,'0'):'')
}
function rangeText(c){
 if(!Number.isFinite(c.start))return '';
 if(c.source==='local')return secondsRange(c);
 const first=Math.floor(c.start/2)+1;
 const last=Math.ceil(c.end/2);
 return (first===last?'Bar '+first:'Bars '+first+'–'+last)+' · '+stamp(c.start)+'–'+stamp(c.end);
}
function defaultName(c){
 if(!c.cycle)return 'Manual pass';
 if(c.source==='local')return 'Range '+secondsRange(c);
 return markerFor(c.start,c.end)?.name||rangeText(c).split(' · ')[0];
}
function draftName(c){
 return state.rangeNames[rangeKey(c)]||'';
}
function syncRange(){
 if(configuration.source==='local'){
  const l=state.local;
  Object.assign(configuration,{start:l.start,end:l.end,cycle:l.cycle,sourceId:l.sourceId,sourceName:state.sources[l.sourceId]?.name||''});
 }else{
  delete configuration.sourceId;delete configuration.sourceName;
  Object.assign(configuration,state.timeline);
 }
 configuration.section=draftName(configuration)||defaultName(configuration);
}
function setRange(start,end,cycle=true){
 pause();
 position=0;
 state.timeline={start,end,cycle};
 syncRange();
 renderSettings();
}
function toggleLoop(){
 if(configuration.cycle)setRange(0,songLength,false);
 else{
  const r=state.lastCycle||arrangement[1];
  setRange(r.start,r.end);
 }
}
function setMarker(i){
 const marker=arrangement[i];
 setRange(marker.start,marker.end);
}
function renameRange(input){
 const c=configuration;
 state.rangeNames[rangeKey(c)]=input.value.trim();
 c.section=input.value.trim()||defaultName(c);
 updateAB();
}
function styleField(){
 return '<label class="styleLabel"><span>Style &amp; references <small>Optional</small></span>'+
 '<textarea id="stylePrompt" rows="3" placeholder="Organic sound, acoustic guitar, big chorus. Add a reference song or artist…" oninput="updateStyle(this.value)">'+esc(state.style)+'</textarea></label>';
}
function updateStyle(text){
 state.style=text;
 if(coach==='Lyrics')persist();
 else updateAB();
}
function timelineUI(){
 const c=configuration;
 if(c.cycle)state.lastCycle={start:c.start,end:c.end};
 const buttons=arrangement.map((m,i)=>'<button aria-pressed="'+(c.cycle&&c.start===m.start&&c.end===m.end)+'" onclick="setMarker('+i+')">'+m.name+'</button>').join('');
 return '<div class="timeline"><div class="between"><button id="loop" aria-label="Cycle" aria-pressed="'+c.cycle+'" onclick="toggleLoop()">'+icon('loop')+'Cycle '+(c.cycle?'on':'off')+'</button><small>Logic demo</small></div>'+
 '<div class="ruler" id="ruler" title="Drag across the ruler to set a cycle range" role="group" aria-label="Cycle ruler"><div id="stripe"></div></div>'+
 '<div class="markers">'+buttons+'</div>'+
 '<div class="between rangeLine"><span id="barLabel">'+(c.cycle?rangeText(c):'From playhead to stop')+'</span><button class="subtle" onclick="rangeDialog()">Edit</button></div>'+
 '<label class="nameField">'+icon('edit')+'<input id="rangeName" aria-label="Optional capture name" placeholder="'+esc(defaultName(c))+'" value="'+esc(draftName(c))+'" maxlength="80" oninput="renameRange(this)"></label></div>';
}
function rangeDialog(){
 const c=configuration;
 const bars=Array.from({length:songLength/2},(_,i)=>i+1);
 dialog('Set demo cycle','<form id="rangeEdit"><label>First bar<select id="firstBar">'+options(bars,1+c.start/2)+'</select></label><label>Last bar<select id="lastBar">'+options(bars,c.end/2)+'</select></label><button class="primary">Set cycle</button></form>');
 $('rangeEdit').onsubmit=e=>{
  e.preventDefault();
  const a=(Number($('firstBar').value)-1)*2;
  const b=Number($('lastBar').value)*2;
  if(b<=a){$('lastBar').setCustomValidity('Choose the same bar or a later one.');$('lastBar').reportValidity();return}
  $('modal').close();setRange(a,b)
 };
 $('rangeEdit').onchange=()=>$('lastBar').setCustomValidity('');
}
function bindRuler(){
 const ruler=$('ruler'),stripe=$('stripe');
 const barAt=e=>Math.max(0,Math.min(11,Math.floor((e.clientX-ruler.getBoundingClientRect().left)/ruler.clientWidth*12)));
 function paint(start,end){
  stripe.style.left=100*start/songLength+'%';
  stripe.style.width=100*(end-start)/songLength+'%';
 }
 paint(configuration.start,configuration.cycle?configuration.end:0);
 let first;
 function drag(e){
  const last=barAt(e);
  const start=2*Math.min(first,last),end=2*(Math.max(first,last)+1);
  paint(start,end);$('barLabel').textContent=rangeText({start,end});
  return {start,end}
 }
 ruler.onpointerdown=e=>{ruler.setPointerCapture(e.pointerId);first=barAt(e);drag(e)};
 ruler.onpointermove=e=>{if(ruler.hasPointerCapture(e.pointerId))drag(e)};
 ruler.onpointerup=e=>{if(first===undefined)return;const {start,end}=drag(e);setRange(start,end)};
 ruler.onpointercancel=renderSettings;
}
function samePass(c,prior){
 if((c.source==='local')!==(prior.source==='local'))return false;
 if(c.source==='local')return sourceFamily(c.sourceId)===sourceFamily(prior.sourceId)&&c.start===prior.start&&c.end===prior.end;
 return c.mode===prior.mode&&label(c)===label(prior)&&c.start===prior.start&&c.end===prior.end;
}
function updateAB(){
 if(!$('listen'))return persist();
 document.querySelectorAll('#ab button').forEach((b,i)=>{
  const on=Boolean(i)===configuration.b;
  b.classList.toggle('on',on);b.setAttribute('aria-pressed',on)
 });
 const repeat=current.date&&samePass(configuration,current.c)&&configuration.cycle;
 const changed=state.style.trim()!==(current.c.style||'');
 let hint=configuration.cycle?'Capture one cycle, or drag the yellow ruler to change the range.':'Listen from the playhead, then press Stop.';
 if(configuration.source==='local')hint=!localReady()?'Choose a WAV bounce to measure it. The audio stays on this device.':configuration.cycle?'Listen plays the range once, then measures its exact samples.':'Listen from the playhead, then press Stop & analyze.';
 else if(configuration.b)hint=descriptions[coach][1];
 if(changed)hint='Your style and references apply to the next take.';
 $('help').textContent=hint;
 $('listen').innerHTML=icon('wave')+(repeat?'Reassess':'Listen');
 $('listen').disabled=configuration.source==='local'&&!localReady();
 persist()
}
function captureControls(active){
 capturing=active;
 $('settings').classList.toggle('busy',active);
 $('settings').querySelectorAll('button,input,select,textarea').forEach(el=>el.disabled=active&&el.id!=='listen');
 $('wave').inert=active;
 if($('ruler'))$('ruler').inert=active;
 if(active){
  $('listen').textContent=configuration.cycle?'Cancel capture':'Stop & analyze';
  $('help').textContent=configuration.cycle?'Listening for one cycle…':'Listening from '+timecode(manualStart)+'…';
 }else updateAB();
}
function cancelPass(){
 if(!capturing)return;
 pause();captureControls(false);position=0;draw()
}
function beginPass(){
 if(capturing){
  if(configuration.cycle)cancelPass();
  else finishPass(readPosition());
  return
 }
 if(configuration.source==='local'&&!localReady())return notify('Choose a WAV file first');
 if(configuration.source!=='local'&&configuration.mode===2&&configuration.ids.length<2)return notify('Select at least two tracks');
 pause();
 if(configuration.cycle||duration-position<.1)position=0;
 manualStart=position;
 captureControls(true);
 try{play()}catch{cancelPass();notify('Audio unavailable. Try playback again.')}
}
function finishPass(end){
 const c=structuredClone(configuration);
 const start=manualStart;
 if(c.source==='local'){
  cancelPass();
  if(!c.cycle){
   c.start=Math.round((offset+start)*1e6)/1e6;c.end=Math.round((offset+end)*1e6)/1e6;
   if(c.section==='Manual pass')c.section='From '+c.start.toFixed(3)+' s';
  }
  if(c.end-c.start<.1)return notify('Listen for a longer passage.');
  return saveLocalTake(c)
 }
 let measured=peak;
 if(!c.cycle){
  c.start=Number(start.toFixed(2));c.end=Number(end.toFixed(2));
  if(c.section==='Manual pass')c.section='From '+stamp(c.start);
  measured=0;
  for(let i=Math.floor(start*hz);i<Math.floor(end*hz);i++)measured=Math.max(measured,Math.abs(audio[i]));
 }
 cancelPass();
 if(end-start<.1)return notify('Listen for a longer passage.');
 saveTake(c,measured)
}
function saveTake(c,measured,extra={}){
 c.style=state.style.trim();
 const previous=current.date&&samePass(c,current.c)&&coach!=='Lyrics';
 const carry=previous&&c.style===(current.c.style||'')&&c.sourceId===current.c.sourceId;
 const entry={coach,c,date:Date.now(),peak:measured,lyrics:state.lyrics,status:carry?{...current.status}:{},ref:previous?current.date:0,...extra};
 state.history.unshift(entry);current=entry;selected=0;state.last[coach]=entry.date;persist();
 renderHeader();
 if(coach==='Lyrics'){notify('Draft saved to History');return}
 updateAB();renderWork();renderChat();
 if(mobile())jump('work')
}
function analyze(){
 if(coach!=='Lyrics')return beginPass();
 if(!state.lyrics.trim())return notify('Enter a lyric first');
 saveTake(structuredClone(configuration),0)
}
