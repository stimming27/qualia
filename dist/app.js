const $=id=>document.getElementById(id);
const shapes={
 wave:'M2 10v4M6 6v12M10 3v18M14 7v10M18 5v14M22 10v4',
 history:'M3 11a9 9 0 1 1 2 7M3 4v7h7M12 7v5l3 2',
 play:'M6 4v16l13-8Z',pause:'M8 5v14M16 5v14',
 chart:'M3 20h18M6 16V9M12 16V3M18 16v-5',
 chat:'M21 12a9 9 0 0 1-9 9 10 10 0 0 1-4-.9L3 21l1-5a9 9 0 1 1 17-4ZM8 10h8M8 14h5',
 single:'M3 5h18v14H3zM7 11v2M10 8v8M13 10v4M16 9v6',
 multi:'M3 3h18v7H3zM3 14h18v7H3zM7 6h5M7 17h9',
 stem:'m12 3 10 5-10 5L2 8l10-5Zm-10 9 10 5 10-5M2 16l10 5 10-5',
 edit:'M4 16 16 4l4 4L8 20H4zM14 6l4 4',
 loop:'M4 11V8q0-3 3-3h13l-3-3M20 13v3q0 3-3 3H4l3 3',
 close:'M6 6l12 12M6 18 18 6'
};
function icon(name){return '<svg aria-hidden="true" viewBox="0 0 24 24"><path d="'+shapes[name]+'"/></svg>'}
function esc(value){const el=document.createElement('span');el.textContent=String(value);return el.innerHTML.replaceAll('"','&quot;')}
const coaches=['Creative','Lyrics','Mixing','Mastering'];
const modes=['Full Mix','Single Track','Multiple Tracks','Stem'];
const descriptions={
 Creative:['Try a different arrangement','B brings up the pad and softens the accompaniment.'],
 Lyrics:['Listen for space between phrases','B lowers the backing to highlight the lead melody.'],
 Mixing:['Check the balance','B brings the lead forward and reduces keys and bass.'],
 Mastering:['Check the final level','B adds soft saturation and extra level.']
};
const starter={name:'World on Fire',artist:'GAFUFA',goal:'Keep the hook clear as the chorus builds.',lyrics:'We pretend we don’t see\nWhile we stare at our screens',history:[],notes:[],chats:{}};
let state=starter;
try{state=JSON.parse(localStorage.getItem('music-coach-v4'))||starter}catch{}
function persist(){try{localStorage.setItem('music-coach-v4',JSON.stringify(state))}catch{notify('Changes kept for this visit only')}}
let coach='Mixing',configuration={mode:0,ids:[0,2],solo:0,stem:'Drums',section:'Chorus',cycle:true,start:8,end:16,style:'',b:false};
let toastTimer;
function notify(text){$('toast').textContent=text;$('toast').hidden=false;clearTimeout(toastTimer);toastTimer=setTimeout(()=>$('toast').hidden=true,2400)}
function options(list,current){return list.map(v=>'<option '+(v===current?'selected':'')+'>'+esc(v)+'</option>').join('')}
function field(title,key,list,value){return '<label>'+title+'<select id="'+key+'" onchange="changeField(this)">'+options(list,value)+'</select></label>'}
function trackIDs(c=configuration){return [tracks.map((_,i)=>i),[c.solo],c.ids,stems[c.stem]][c.mode]}
function label(c=configuration){if(c.source==='local')return c.sourceName||'Local WAV';return ['Full Mix',tracks[c.solo],c.ids.map(i=>tracks[i]).join(' + '),c.stem][c.mode]}
function variant(b){
 configuration.b=b;
 buildAudio(trackIDs(),configuration,b?coach:null);updateAB();
 if(!playing&&trackIDs().length)play()
}
function suggestions(c){
 const style=(c.style||'').toLowerCase(),sourceName=label(c);
 const acoustic=/acoustic|organic|natural|unplugged|folk/.test(style);
 const big=/big|large|anthem|wide|huge|soaring|expansive/.test(style);
 const intimate=/intimate|warm|subtle|soft|gentle|stripped/.test(style);
 if(coach==='Creative')return [
 ['Add an answering part','Leave a gap after the lead phrase. Try a two-note reply using '+(acoustic?'fingerpicked acoustic guitar':style.includes('electronic')?'a short plucked synth':'muted electric guitar')+'.','Play the reply on beats three and four. Leave the next downbeat open.'],
 big?['Build a bigger chorus','Leave the first verse sparse so the chorus has room to grow.','Double the rhythm part in the chorus and bring in a high harmony on the hook.']:['Try another arrangement','Build tension by removing the bass and drums just before the hook. Bring them back together.','Compare the original groove with a one-beat pause.'],
 ['Explore a different style','Keep the harmony and change the rhythm. '+(style.includes('electronic')?'Try a half-time acoustic feel.':'Try a pulsing new-wave bass against short offbeat chords.'),'Use B to audition a softer, pad-led backing.']];
 if(coach==='Mastering')return [
 acoustic?['Keep the attack natural','A little more level can soften the pick attack and the first drum hit.','Match the volumes, then compare how the first note of each phrase comes through.']:['Compare loudness','B adds soft saturation to the demo. Match perceived playback volume before judging clarity.','Switch between A and B and follow the drum attack.'],
 ['Check peak level','The demo meter shows sample peak. A true-peak measurement would be needed for a final delivery check.','Listen for rough edges on the loudest hits.'],
 ['Preserve movement','Compare the energy in the verse and chorus.','Back off limiting if the chorus loses its lift.']];
 const first=[
 intimate&&!acoustic?['Keep the lead close','Let the lead stay up front while the backing adds warmth.','Try a shorter reverb tail and compare the space between notes.']:acoustic?['Preserve the acoustic attack','Keep the pick and finger sounds audible around the lead line.','Try riding the backing down 1 dB under the melody before compressing it.']:['Lead clarity','Listen for the lead melody when the electric keys enter.','Try lowering the keys 1.5 dB before raising the lead.'],
 ['Track dynamics','Check how the '+sourceName.toLowerCase()+' changes from note to note.','Try a small automation move on a loud note. Check it in the full mix.'],
 ['Instrument separation','Listen to '+sourceName+' together, then solo each part over the same bars.','Lower the supporting part 1 dB and check whether the lead becomes easier to follow.'],
 ['Stem balance','Listen to the '+sourceName.toLowerCase()+' as a group. Compare its impact against the full mix.','Bypass bus compression and match the listening level.']
 ][c.mode];
 return [first,['Low-end balance','The kick attack and bass line should both be easy to follow.','Select Multiple Tracks and isolate Kick and Bass.'],big?['Keep the chorus expansive','Compare the width at the chorus entrance with the last verse line.','Try widening the doubled parts only in the chorus. Check the lead in mono.']:['Recheck the full mix','A solo can hide how an instrument interacts with the arrangement.','Switch to Full Mix and check the same passage at a lower volume.']];
}
function dialog(title,html){
 $('modal').innerHTML='<div class="between"><h2>'+title+'</h2><button aria-label="Close" onclick="document.getElementById(\'modal\').close()">'+icon('close')+'</button></div>'+html;
 $('modal').showModal()
}
$('modal').onclick=e=>{if(e.target===$('modal')&&e.clientX<$('modal').getBoundingClientRect().left)$('modal').close()};
function editSong(){
 dialog('Song details','<form id="edit"><label>Song title<input id="name" required maxlength="60" value="'+esc(state.name)+'"></label><label>Artist<input id="artist" required maxlength="60" value="'+esc(state.artist)+'"></label><label>Creative goal<textarea id="goal">'+esc(state.goal)+'</textarea></label><button class="primary">Save changes</button></form>');
 $('edit').onsubmit=e=>{e.preventDefault();for(const key of ['name','artist','goal'])state[key]=$(key).value.trim()||state[key];persist();$('modal').close();renderHeader();if(coach==='Lyrics')renderSettings()}
}
function historyPanel(){
 const list=state.history.map((h,i)=>'<button class="listbtn" onclick="loadCapture('+i+')"><span>'+esc((h.coach==='Lyrics'?'Lyric draft':label(h.c)))+'<small>'+h.coach+' · '+esc(h.c.section)+' · '+(h.c.b?'B':'A')+' · '+new Date(h.date).toLocaleTimeString()+'</small></span>Review</button>').join('');
 dialog('Session history','<p class="small">'+esc(state.goal)+'</p><h3>Captures</h3>'+(list||'<p class="small">Choose Listen to save your first capture.</p>')+'<h3>Saved suggestions</h3>'+(state.notes.map((note,i)=>'<div class="card">'+esc(note)+'<div class="chips"><button onclick="removeNote('+i+')">Remove</button></div></div>').join('')||'<p class="small">Save suggestions from Insights to see them here.</p>'))
}
function removeNote(i){state.notes.splice(i,1);persist();$('modal').close();if(coach!=='Lyrics')renderWork();historyPanel()}
state.style??='';
state.sources??={};
state.local??={sourceId:null,start:0,end:0,cycle:true,asRevision:true};
state.rangeNames??={};
state.timeline??={start:8,end:16,cycle:true};
const initialSettings=structuredClone(configuration);
for(const item of [...state.history,...Object.values(state.examples||{})]){
 const c=item.c;
 if(c.start===undefined){
  const m=arrangement.find(m=>m.name===c.section)||arrangement[1];
  Object.assign(c,{cycle:true,start:m.start,end:m.end,style:''})
 }
}
state.views??={};
state.examples??={};
state.last??={};
state.preference??={tone:'Conversational',focus:'Word choice'};
let current,selected=0,selection=null,previousDraft=null,alternatives=[];
const mobile=()=>matchMedia('(max-width:905px)').matches;
const button=(title,action,cls='')=>'<button class="'+cls+'" onclick="'+esc(action)+'">'+esc(title)+'</button>';
function jump(id){$(id).scrollIntoView({block:'start'})}
function renderHeader(){
 $('project').innerHTML='<button class="song" onclick="editSong()" aria-label="Edit song"><span class="art"></span><span><strong>'+esc(state.name)+'</strong><small>'+esc(state.artist)+'</small></span>'+icon('edit')+'</button>';
 $('coach').innerHTML=options(coaches.map(c=>c+' Coach'),coach+' Coach');
 $('session').innerHTML=icon('history')+'History';
 $('history').textContent=state.history.length+(state.history.length===1?' capture':' captures');
 $('jumpWork').textContent=coach==='Lyrics'?'Lyrics':coach==='Creative'?'Ideas':'Analysis';
 $('chatHeading').innerHTML=icon('chat')+coach+' Coach';
}
$('history').onclick=historyPanel;
$('coach').onchange=e=>switchCoach(coaches[e.target.selectedIndex]);
function switchCoach(next,record=null){
 cancelPass();pause();
 coach=next;
 const saved=state.history.filter(h=>h.coach===coach);
 const example=state.examples[coach]??={c:structuredClone(initialSettings),coach,date:0};
 current=record||saved.find(h=>h.date===state.last[coach])||saved[0]||example;
 current.status??={};
 selected=current.selected??0;
 configuration=structuredClone(record?.c||state.views[coach]||current.c);
 if(record?.c.source==='local'&&state.sources[record.c.sourceId])state.local.sourceId=record.c.sourceId;
 state.last[coach]=current.date;
 state.views[coach]=configuration;
 syncRange();
 persist();
 renderHeader();renderSettings();renderWork();renderChat()
}
function renderSettings(){
 $('settings').scrollTop=0;
 updateFootnote();
 const c=configuration;
 if(coach==='Lyrics'){
  $('settings').innerHTML='<h2>'+icon('edit')+'Writing settings</h2>'+
  field('Tone','tone',['Conversational','Poetic','Direct'],state.preference.tone)+
  field('Focus','focus',['Word choice','Phrasing','Imagery'],state.preference.focus)+styleField()+
  '<div class="eyebrow">Song goal</div><div class="context">'+esc(state.goal)+'</div><div class="chips">'+button('Edit song','editSong()')+'</div><div class="eyebrow">Versions</div><p class="note">Edits save on this device. Capture a draft to revisit it in History.</p>'+button('Save draft version','analyze()','primary');
  return
 }
 const icons=['wave','single','multi','stem'];
 let html='<h2>'+icon('wave')+(coach==='Creative'?'Demo settings':'Capture settings')+'</h2>';
 if(coach==='Mixing')html+=sourceChoice();
 if(localMode()){
  $('settings').innerHTML=html+localSettings();
  if(localReady()){useLocalAudio();setupWave()}
  updateAB();
  return
 }
 html+='<div class="eyebrow">Source</div>';
 html+='<div class="modes">'+modes.map((m,i)=>'<button class="'+(c.mode===i?'on':'')+'" aria-pressed="'+(c.mode===i)+'" onclick="selectMode('+i+')">'+icon(icons[i])+m+'</button>').join('')+'</div>';
 if(c.mode===2)html+='<div class="chips">'+tracks.map((name,i)=>button(name,'toggleTrack('+i+')',c.ids.includes(i)?'on':'')).join('')+'</div>';
 html+='<div class="fields">'+(c.mode===1?field('Instrument','solo',tracks,tracks[c.solo]):c.mode===3?field('Stem','stem',Object.keys(stems),c.stem):'')+'</div>';
 html+=styleField()+timelineUI();
 html+=waveBlock();
 html+='<div id="ab" class="row"><button onclick="variant(false)">A · Original</button><button onclick="variant(true)">B · Preview</button></div><p class="note" id="help"></p><button class="primary" id="listen" onclick="analyze()"></button>';
 $('settings').innerHTML=html;
 buildAudio(trackIDs(),c,c.b?coach:null);setupWave();bindRuler();updateAB();
}
function waveBlock(){
 return '<div class="wave"><div class="between"><span class="row"><i class="dot"></i><span id="sourceName">'+esc(label())+'</span></span><span id="clock"></span></div><canvas id="wave" role="slider" tabindex="0" aria-label="Seek '+(localMode()?'local':'demo')+' audio" aria-valuemin="0" aria-valuemax="24"></canvas><div class="between"><div class="row"><button id="play" onclick="playing?pause():play()" aria-label="Play"></button></div><div class="row"><span class="meter"></span><small id="peak"></small></div></div></div>'
}
function changeField(el){
 if(coach==='Lyrics'){state.preference[el.id]=el.value;persist();return}
 if(el.id==='solo')configuration.solo=el.selectedIndex;else configuration[el.id]=el.value;
 buildAudio(trackIDs(),configuration,configuration.b?coach:null);
 $('sourceName').textContent=label();updateAB()
}
function selectMode(index){configuration.mode=index;renderSettings()}
function toggleTrack(i){
 const ids=configuration.ids;
 if(ids.length===1&&ids.includes(i))return notify('Keep one track selected');
 configuration.ids=ids.includes(i)?ids.filter(j=>j!==i):[...ids,i];renderSettings()
}
function loadCapture(i){
 cancelPass();
 const item=state.history[i];
 if(item.coach==='Lyrics'){
  dialog('Saved lyric draft',(item.c.style?'<div class="takeStyle"><small>Style &amp; references</small>'+esc(item.c.style)+'</div>':'')+'<div style="white-space:pre-wrap">'+esc(item.lyrics)+'</div><div class="chips">'+button('Restore draft','restoreDraft('+i+')','on')+'</div>');return
 }
 $('modal').close();switchCoach(item.coach,item);if(mobile())jump('work')
}
function restoreDraft(i){
 $('modal').close();previousDraft=state.lyrics;state.lyrics=state.history[i].lyrics;selection=null;alternatives=[];
 switchCoach('Lyrics',state.history[i]);if(mobile())jump('work')
}
function findings(){return current.c.source==='local'?localFindings():suggestions(current.c)}
function renderWork(){
 $('work').scrollTop=0;
 $('work').classList.toggle('writing',coach==='Lyrics');
 if(coach==='Lyrics'){renderEditor();return}
 const entries=state.history.filter(h=>h.coach===coach);
 const revisionList=entries.map((h,i)=>'<option value="'+h.date+'" '+(h===current?'selected':'')+'>Take '+(entries.length-i)+' · '+esc(label(h.c))+' · '+esc(h.c.section)+'</option>').join('');
 if(selected>=findings().length)selected=0;
 const local=current.c.source==='local';
 const list=findings(),done=list.filter((_,i)=>current.status[i]==='Done').length,ignored=list.filter((_,i)=>current.status[i]==='Ignored').length;
 const total=list.length-ignored;
 const prior=state.history.find(h=>h.date===current.ref);
 const range=rangeText(current.c);
 const place=range.startsWith(current.c.section+' · ')?range:current.c.section+' · '+range;
 let meta=label(current.c)+' · '+place+' · '+(current.c.b?'B':'A');
 if(current.peak)meta+=' · '+(20*Math.log10(current.peak)).toFixed(1)+' dBFS';
 if(prior?.peak)meta+=' · '+(20*Math.log10(current.peak/prior.peak)).toFixed(1)+' dB change';
 if(local)meta=localMeta(current,prior);
 $('work').innerHTML='<div class="between"><h2>'+(coach==='Creative'?'Creative ideas':'Analysis')+'</h2>'+(entries.length?'<select id="revision" aria-label="Analysis history" onchange="review(this.value)">'+revisionList+'</select>':'<small>Sample take</small>')+'</div><div class="meta">'+esc(meta)+'</div>'+(local?measurementTable(current):'')+takeStyle()+'<div class="between"><h3>Recommendations</h3><small>'+done+' of '+total+' done'+(ignored?' · '+ignored+' ignored':'')+'</small></div><div class="progress"><div style="width:'+(total?done/total*100:0)+'%"></div></div>'+list.map(renderItem).join('')+(local?'':'<div class="chips">'+button('Audition B','audition()')+(coach==='Mixing'?button('Solo kick + bass','isolate()'):'')+'</div>')
}
function review(id){
 cancelPass();
 current=state.history.find(h=>h.date===Number(id));current.status??={};state.last[coach]=current.date;
 selected=current.selected??0;persist();updateAB();renderWork();renderChat()
}
function renderItem([title,body,step],i){
 const status=current.status[i]||'Suggested',done=status==='Done',focus=selected===i;
 const saved=state.notes.includes(note(i));
 let html='<article class="result '+(focus?'focus':'')+'"><div class="row"><button class="check '+(done?'checked':'')+'" aria-pressed="'+done+'" aria-label="'+(done?'Reopen ':'Mark done ')+esc(title)+'" onclick="mark('+i+',this)">'+(done?'✓':'')+'</button><button class="heading" aria-pressed="'+focus+'" onclick="focusItem('+i+')">'+esc(title)+'</button><span class="status '+(['Done','Accepted'].includes(status)?'active':'')+'">'+status+'</span></div>';
 if(focus){
  html+='<p>'+esc(body)+'</p><p class="step">'+esc(step)+'</p><div class="chips">';
  const labels=status==='Ignored'?['Restore']:done?['Reopen']:status==='Accepted'?['Done','Ignore']:['Accept','Done','Ignore'];
  html+=labels.map(t=>button(t,'mark('+i+',this)',t==='Accept'?'on':'')).join('')+button('Ask coach','askItem('+i+')')+button(saved?'Saved ✓':'Save','saveNote('+i+')')+'</div>';
 }
 return html+'</article>'
}
function focusItem(i){selected=i;current.selected=i;persist();renderWork();renderChat()}
function mark(i,b){
 const action=b.classList.contains('check')?(current.status[i]==='Done'?'Reopen':'Done'):b.textContent;
 current.status[i]=({Accept:'Accepted',Done:'Done',Ignore:'Ignored',Restore:'Suggested',Reopen:'Accepted'})[action];
 focusItem(i)
}
function note(i){return coach+' · '+current.c.section+' · '+findings()[i][2]}
function saveNote(i){
 const text=note(i);
 if(state.notes.includes(text))state.notes=state.notes.filter(t=>t!==text);else state.notes.unshift(text);
 persist();renderWork()
}
function askItem(i){focusItem(i);respond('How do I try this?',guidance('how'));if(mobile())jump('coachPanel')}
function audition(){
 cancelPass();
 const c=current.c;
 state.timeline={cycle:c.cycle,start:c.cycle?c.start:0,end:c.cycle?c.end:songLength};
 configuration=structuredClone(c);state.views[coach]=configuration;configuration.b=true;
 syncRange();
 pause();
 renderSettings();position=c.cycle?0:c.start;play();if(mobile())jump('settings')
}
function isolate(){
 cancelPass();
 Object.assign(configuration,{mode:2,ids:[3,2],b:false});renderSettings();if(!playing)play();if(mobile())jump('settings')
}
function renderEditor(){
 $('work').innerHTML='<div class="between"><h2>Current lyrics</h2>'+button('Undo change','undoDraft()','subtle')+'</div><p class="small">Select a word, line or verse to work on it with your coach.</p><textarea spellcheck="true" aria-label="Current lyrics" id="lyrics"></textarea><div class="between wrap"><small id="count"></small>'+button('Select verse','selectVerse()')+'</div><div id="msgQuote"></div><div class="chips">'+button('Suggest alternatives','lyricRequest("Suggest alternatives")','on')+button('Ask coach','focusQuestion()')+'</div>';
 const editor=$('lyrics');editor.value=state.lyrics;
 editor.oninput=()=>{state.lyrics=editor.value;previousDraft=null;selection=null;alternatives=[];persist();showSelection()};
 editor.onselect=rememberRange;editor.onkeyup=rememberRange;editor.onclick=()=>{if(editor.selectionStart===editor.selectionEnd){selection=null;alternatives=[];showSelection()}else rememberRange()};
 showSelection();
}
function rememberRange(){
 const editor=$('lyrics');if(!editor)return;
 let a=editor.selectionStart,b=editor.selectionEnd;
 if(a===b)return;
 while(a<b&&/\s/.test(editor.value[a]))a++;
 while(b>a&&/\s/.test(editor.value[b-1]))b--;
 if(b<=a)return;
 if(a!==selection?.a||b!==selection?.b)alternatives=[];
 selection={a,b,text:editor.value.slice(a,b)};
 showSelection()
}
function selectVerse(){
 const editor=$('lyrics'),index=editor.selectionStart;
 const start=state.lyrics.lastIndexOf('\n\n',Math.max(0,index-1));
 const end=state.lyrics.indexOf('\n\n',index);
 editor.focus();editor.setSelectionRange(start<0?0:start+2,end<0?state.lyrics.length:end);rememberRange()
}
function showSelection(){
 $('count').textContent=state.lyrics.trim().split(/\s+/).filter(Boolean).length+' words · Autosaved';
 $('work').querySelector('.subtle').disabled=previousDraft===null;
 $('msgQuote').textContent=selection?'Selected — “'+selection.text+'”':'';
 setTopic();drawChoices()
}
const words={
 pretend:['act like','make believe','convince ourselves'],see:['notice','look','recognize'],stare:['gaze','keep looking','glance'],screens:['phones','displays','glowing screens'],fire:['flames','embers','a blaze'],world:['earth','city','sky'],we:['we all','you and I','all of us'],eyes:['gaze','sight','view'],heart:['pulse','soul','chest'],love:['longing','devotion','affection'],night:['dusk','midnight','darkness'],while:['as','even as','all the while'],"don't":['never','cannot','refuse to']
};
function lyricOptions(text){
 const key=text.toLowerCase().replaceAll('’',"'");
 const direct=Object.hasOwn(words,key)?words[key]:null;
 if(direct)return direct.map(t=>text[0]===text[0].toUpperCase()?t[0].toUpperCase()+t.slice(1):t);
 if(text.includes('\n'))return ['We turn away from the flames\nAnd let the blue light fill the room','We know what’s happening outside\nBut our eyes stay on the screen'];
 if(/\bstare\b/i.test(text))return ['While the screen holds our gaze','With our eyes on the glow','While the blue light fills our eyes'];
 if(/\bpretend\b/i.test(text))return ['We act like we don’t see','We look away again','We watch it all with eyes shut tight'];
 return []
}
function lyricRequest(q){
 if(!selection&&state.lyrics.trim()){selectVerse();if(!selection){$('lyrics').select();rememberRange()}}
 if(!selection)return notify('Select a word or passage first');
 const opts=lyricOptions(selection.text);
 const prefs=state.preference;
 const leadIn=prefs.focus==='Imagery'?'Try one concrete image.':prefs.focus==='Phrasing'?'Sing it once and mark the natural pause.':'Try substituting a phrase with the same stress.';
 const reply=/style|reference/i.test(q)&&state.style?styleAdvice():/rhyme/i.test(q)?'For the hook, try pairing “see” with “free”, “debris” or “memory”.':leadIn+' '+({Conversational:'Read it as if speaking to a friend.',Poetic:'Try letting the image carry the emotion.',Direct:'Lead with the strongest verb.'})[prefs.tone];
 alternatives=opts;
 respond(q,reply+(opts.length?' Choose a replacement below.':' Enter your own replacement below.'),selection.text);drawChoices();
 if(mobile())jump('coachPanel')
}
function drawChoices(){
 const box=$('choice');if(!box)return;
 box.innerHTML='';
 if(!selection||coach!=='Lyrics')return;
 box.innerHTML=alternatives.map((v,i)=>button('Use “'+v+'”','replaceText(alternatives['+i+'])')).join('')+'<form class="row chatbar" id="replace"><input aria-label="Custom replacement" placeholder="Your wording" required><button>Replace</button></form>';
 $('replace').onsubmit=e=>{e.preventDefault();replaceText(e.target.querySelector('input').value)}
}
function replaceText(text){
 if(!selection||!text.trim()||state.lyrics.slice(selection.a,selection.b)!==selection.text)return notify('Select the text again');
 previousDraft=state.lyrics;
 state.lyrics=state.lyrics.slice(0,selection.a)+text+state.lyrics.slice(selection.b);
 selection=null;alternatives=[];persist();renderEditor();if(mobile())jump('work')
}
function undoDraft(){
 if(previousDraft===null)return;
 state.lyrics=previousDraft;previousDraft=null;selection=null;alternatives=[];persist();renderEditor()
}
function setTopic(){
 const lyric=coach==='Lyrics';
 const topic=lyric?selection?.text||'Select text in the lyric editor.':(findings()[selected]||findings()[0])[0];
 $('topic').innerHTML='<small>'+esc(lyric?'Lyric selection':label(current.c)+' · '+current.c.section)+'</small>'+esc(topic)
}
function conversation(){return state.chats[coach]??=[]}
function focusQuestion(){if(mobile())jump('coachPanel');$('question').focus()}
function takeStyle(){
 const text=current.c.style;
 return text?'<div class="takeStyle"><small>Style &amp; references</small>'+esc(text)+'</div>':''
}
function styleAdvice(){
 const text=coach==='Lyrics'?state.style:current.c.style;
 if(!text)return '';
 const intro='Your direction — “'+text.trim()+'”\n\n';
 if(coach==='Creative')return intro+findings()[1][2];
 if(coach==='Mastering')return intro+'Compare the impact of the first chorus hit at matched volume.';
 if(coach==='Lyrics')return intro+'Try singing a shorter line over the same melody.';
 return intro+findings()[0][2]
}
function guidance(q){
 if(/style|reference|direction|sound like/i.test(q)&&current.c.style)return styleAdvice();
 if(current.c.source==='local')return localGuidance(q);

 const [title,body,step]=findings()[selected];
 if(/alternative|instead|another/i.test(q))return ({
  Mixing:['Try automating the supporting part down only while the lead plays.','Shorten the bass note where it overlaps the kick.','Try a quiet playback pass and listen for the first part that disappears.'],
  Creative:['Try a harmony vocal instead of adding an instrument.','Keep the drums going and drop the chords for a bar.','Play a half-time groove against the same chord changes.'],
  Mastering:['Compare the two versions very quietly.','Check the exported file in a second meter.','Try a gentler limiter setting.']
 })[coach][selected];
 if(/why/i.test(q))return body+' '+step;
 return step+' '+({
 Mixing:['Start with a small adjustment. Switch back and check whether the melody is easier to follow.','Solo the pair using the shortcut under the checklist. Then add the rest of the instruments back.','Play the full mix quietly and check the transition into the next section.'],
 Creative:['Play the answer only on alternating lines.','Try it for one transition before changing the whole song.','Use the same tempo while comparing grooves.'],
 Mastering:['Listen to the first snare hit.','Use the same sample rate as the session.','Follow the lift into the chorus.']
 })[coach][selected]
}
function renderChat(){
 $('coachPanel').scrollTop=0;
 setTopic();
 const lyric=coach==='Lyrics';
 const prompts=lyric?['Suggest alternatives','Find a rhyme']:['How do I try this?','Why?','Another option'];
 if(!lyric&&current.c.style)prompts.push('Use my references');
 $('quick').innerHTML=prompts.map(q=>button(q,'submitChat(this.textContent)')).join('');
 $('log').innerHTML='<div class="msg"><b>'+coach+' Coach</b>'+esc(lyric?'Select a word or passage and I’ll keep it in focus while we work.':(findings()[selected]||findings()[0])[1])+'</div>';
 for(const message of conversation())addMessage(message);
 $('log').insertAdjacentHTML('beforeend','<div id="choice"></div>');drawChoices();
 $('log').scrollTop=$('log').scrollHeight;
 $('question').value=state.pending?.[coach]||''
}
function addMessage(m){
 $('log').insertAdjacentHTML('beforeend','<div class="msg me">'+(m.topic?'<small>'+esc(m.topic)+'</small><br>':'')+esc(m.q)+'</div><div class="msg"><b>'+coach+' Coach</b>'+esc(m.a)+'</div>')
}
function respond(q,a,topic=findings()[selected]?.[0]){
 conversation().push({q,a,topic});persist();renderChat()
}
function submitChat(q){
 if(!q.trim())return;
 state.pending??={};state.pending[coach]='';$('question').value='';
 if(coach==='Lyrics')lyricRequest(q);else respond(q,guidance(q))
}
$('question').oninput=e=>{state.pending??={};state.pending[coach]=e.target.value;persist()};
$('composer').onsubmit=e=>{e.preventDefault();submitChat($('question').value)};
switchCoach(coach)
