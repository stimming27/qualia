const tracks=['Lead synth','Electric keys','Bass','Kick','Snare','Hi-hat','Pad'];
const stems={'Drums':[3,4,5],'Melody':[0,1],'Rhythm section':[2,3,4,5],'Keys & pad':[1,6]};
const hz=24000, size=hz*8;
const tau=2*Math.PI;
const layers=tracks.map(()=>new Float32Array(size));
let randomSeed=321;
function noise(){
 randomSeed=(randomSeed*16807)%2147483647;
 return randomSeed/1073741824-1;
}
function tone(track,start,length,note,gain){
 const step=tau*440*Math.pow(2,(note-69)/12)/hz;
 for(let i=0;i<length*hz;i++){
  const t=i/hz, phase=i*step;
  const envelope=Math.min(1,t/(track===6?.28:.009),(length-t)/.055);
  let wave=Math.sin(phase);
  if(track===1)wave=(wave+.28*Math.sin(phase*2.001)+.14*Math.sin(phase*3))*Math.exp(-2.4*t);
  if(track===0)wave=(wave+.24*Math.sin(phase*2)+.12*Math.sin(phase*3))*Math.exp(-1.7*t);
  if(track===2)wave+=.22*Math.sin(phase*2);
  if(track===6)wave+=.35*Math.sin(phase*1.004);
  layers[track][(Math.round(start*hz)+i)%size]+=wave*envelope*gain;
 }
}
function drum(track,start,gain){
 for(let i=0;i<hz*.35;i++){
  const t=i/hz;
  const wave=track===3?Math.sin(tau*(48*t+2.1*(1-Math.exp(-45*t))))*Math.exp(-13*t):
   track===4?(noise()+.4*Math.sin(tau*180*t))*Math.exp(-22*t):noise()*Math.exp(-65*t);
  layers[track][(start*hz+i)%size]+=wave*gain;
 }
}
const chords=[[57,60,64,67],[53,57,60,64],[48,55,59,64],[55,59,62,69]];
const lead=[[72,76,79,76,74],[69,72,76,74,72],[67,71,74,76,79],[74,71,69,67,71]];
chords.forEach((chord,bar)=>{
 const base=bar*2;
 chord.forEach((n,j)=>{tone(6,base,2.1,n,.022);[0,.75,1.5].forEach(t=>tone(1,base+t+j*.012,.75,n,.049))});
 [0,.5,.875,1.5].forEach((t,j)=>tone(2,base+t,.37,chord[0]-(j===2?0:12),.16));
 [0,.375,.75,1.25,1.5].forEach((t,j)=>tone(0,base+t,.31,lead[bar][j],.112));
 [0,.75,1].forEach(t=>drum(3,base+t,.32));
 [.5,1.5].forEach(t=>drum(4,base+t,.16));
 for(let i=0;i<8;i++)drum(5,base+i*.25,i%2?.066:.034);
});
const arrangement = [
 {name:'Verse 1',start:0,end:8,gains:[.86,1,.9,.78,.55,.5,.7]},
 {name:'Chorus',start:8,end:16,gains:[1,1,1,1,1,1,1]},
 {name:'Bridge',start:16,end:24,gains:[.8,1.2,.7,.6,.3,.4,2]}
];
const songLength=arrangement.at(-1).end;
let context,source,audio,position=0,started=0,frame,playing=false,peak=0,peaks=[];
let duration=8,offset=8,capturing=false,manualStart=0;
let playChannels=null,playRate=hz; // set for a local file; null for the synthesized demo
function timecode(t){
 const whole=Math.floor(t);
 return String(Math.floor(whole/60)).padStart(2,'0')+':'+String(whole%60).padStart(2,'0');
}
function buildAudio(ids,range,variant){
 const resume=playing;
 pause();
 const nextOffset=range.cycle?range.start:0;
 const nextDuration=range.cycle?range.end-range.start:songLength;
 if(nextOffset!==offset||nextDuration!==duration)position=0;
 offset=nextOffset;
 duration=nextDuration;
 audio=new Float32Array(hz*duration);
 playChannels=null;playRate=hz;
 peak=0;
 for(let i=0;i<audio.length;i++){
  const index=i+offset*hz;
  const gains=arrangement[Math.floor(index/size)].gains;
  let sample=0;
  for(const id of ids){
   let gain=gains[id];
   if(variant==='Mixing')gain*=id===0?1.25:id===1?.69:id===2?.87:1;
   if(variant==='Creative')gain*=id===6?2.8:id===1?.5:id===0?1.1:.82;
   if(variant==='Lyrics')gain*=id===0?1.35:.63;
   sample+=layers[id][index%size]*gain;
  }
  if(variant==='Mastering')sample=Math.tanh(2.3*sample)*.71;
  audio[i]=sample;
  peak=Math.max(peak,Math.abs(sample));
 }
 peaks=[];
 for(let i=0;i<audio.length;i+=240){
  let max=0;
  for(let j=i;j<i+240;j++)max=Math.max(max,Math.abs(audio[j]));
  peaks.push(max);
 }
 if(resume)play();
 else draw();
}
// Plays [start, end) seconds of a decoded file at its own sample rate. Peaks are kept at 100 per second.
function loadPlayback(channels,rate,start,end){
 const resume=playing;
 pause();
 const first=Math.round(start*rate),last=Math.min(channels[0].length,Math.round(end*rate));
 if(start!==offset||(last-first)/rate!==duration)position=0;
 offset=start;
 duration=(last-first)/rate;
 playChannels=channels.map(ch=>ch.subarray(first,last));
 playRate=rate;
 const step=Math.max(1,Math.round(rate/100)),n=last-first;
 peak=0;peaks=[];
 for(let i=0;i<n;i+=step){
  let max=0;
  for(const ch of playChannels)for(let j=i;j<Math.min(i+step,n);j++)max=Math.max(max,Math.abs(ch[j]));
  peaks.push(max);peak=Math.max(peak,max);
 }
 if(resume)play();
 else draw();
}
function readPosition(){
 if(!playing)return position;
 const elapsed=Math.max(0,context.currentTime-started);
 return source.loop?elapsed%duration:Math.min(duration,elapsed);
}
function draw(){
 const canvas=document.querySelector('#wave');
 if(!canvas)return;
 const w=canvas.clientWidth,h=canvas.clientHeight;
 if(!w)return;
 const g=canvas.getContext('2d');
 const ratio=window.devicePixelRatio||1;
 if(canvas.width!==Math.round(w*ratio)||canvas.height!==Math.round(h*ratio)){
  canvas.width=Math.round(w*ratio);canvas.height=Math.round(h*ratio);
 }
 g.setTransform(ratio,0,0,ratio,0,0);g.clearRect(0,0,w,h);
 const pad=15,span=w-pad*2,mid=h*.54,now=readPosition();
 g.font='12px monospace';
 for(let n=0;n<=8;n++){
  const x=pad+span*n/8;
  g.fillStyle='#233032';g.fillRect(x,24,1,h-31);
  g.textAlign=n===8?'right':'left';g.fillStyle='#91a19f';
  if(n%4===0)g.fillText(timecode(offset+duration*n/8),x,15);
 }
 const max=Math.max(.12,peak);
 for(let x=0;x<span;x+=3){
  const a=peaks[Math.floor(x/span*peaks.length)]||0;
  const y=Math.max(2,a/max*(h*.36));
  g.fillStyle=x/span<now/duration?'#dcfff0':'#67caa6';
  g.fillRect(pad+x,mid-y,2,y*2);
 }
 g.fillStyle='#eafff7';g.fillRect(pad+span*now/duration,22,1.5,h-26);
 document.querySelector('#clock').textContent=timecode(offset+now)+' / '+timecode(offset+duration);
 canvas.setAttribute('aria-valuemax',duration);
 canvas.setAttribute('aria-valuenow',now.toFixed(2));
 document.querySelector('#peak').textContent=peak?(20*Math.log10(peak)).toFixed(1)+' dBFS':'Silent';
 document.querySelector('.meter').style.setProperty('--peak',Math.min(100,100*(playing?(peaks[Math.floor(now*100)]||0)*1.9:peak))+'%');
}
function pause(){
 position=readPosition();
 playing=false;
 if(source){source.onended=null;source.stop();source=null}
 cancelAnimationFrame(frame);
 updateTransport();
}
function updateTransport(){
 const b=document.querySelector('#play');if(!b)return;
 b.innerHTML=icon(playing?'pause':'play');
 b.setAttribute('aria-label',playing?'Pause':'Play');
}
function play(){
 if(playing)return;
 context??=new (window.AudioContext||window.webkitAudioContext)();
 context.resume();
 source=context.createBufferSource();
 const chans=playChannels||[audio],rate=playChannels?playRate:hz;
 const buffer=context.createBuffer(chans.length,chans[0].length,rate);
 chans.forEach((ch,i)=>buffer.copyToChannel(ch,i));
 source.buffer=buffer;source.loop=configuration.cycle&&!capturing;
 source.connect(context.destination);
 started=context.currentTime-position;
 source.start(0,position);
 source.onended=()=>{
  if(capturing)finishPass(duration);
  else{pause();position=0;draw()}
 };
 playing=true;updateTransport();
 function tick(){draw();if(playing)frame=requestAnimationFrame(tick)}
 tick();
}
function seek(seconds){
 const resume=playing;pause();
 position=Math.max(0,Math.min(duration-.01,seconds));
 if(resume)play();else draw();
}
function setupWave(){
 const c=document.querySelector('#wave');
 const move=e=>seek((e.clientX-c.getBoundingClientRect().left-15)/(c.clientWidth-30)*duration);
 c.onpointerdown=e=>{c.setPointerCapture(e.pointerId);move(e)};
 c.onpointermove=e=>{if(c.hasPointerCapture(e.pointerId))move(e)};
 c.onkeydown=e=>{if(e.key==='ArrowRight'||e.key==='ArrowLeft'){e.preventDefault();seek(readPosition()+(e.key==='ArrowRight'?.25:-.25))}};
 updateTransport();draw();
}
window.addEventListener('resize',draw);
