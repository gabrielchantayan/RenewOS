'use strict';
const $ = s => document.querySelector(s);
const icons = {
  reset:'M3 11a9 9 0 1 1 2 7M3 4v7h7',bookmark:'M6 4q0-1 1-1h10q1 0 1 1v17l-6-4-6 4Z',
  download:'M12 3v12m-5-5 5 5 5-5M4 15v5h16v-5',check:'M4 12l5 5L20 6',close:'M6 6l12 12M6 18 18 6',
  sun:'M12 2v2m0 16v2M2 12h2m16 0h2M5 5l1 1m12 12 1 1M5 19l1-1M18 6l1-1M7 12a5 5 0 1 0 10 0 5 5 0 1 0-10 0',
  moon:'M21 14a9 9 0 1 1-11-11 9 9 0 0 0 11 11Z',music:'M9 18V6l12-3v12M9 9l12-3M9 18a3.5 2.5 0 1 1-7 0 3.5 2.5 0 1 1 7 0M21 15a3.5 2.5 0 1 1-7 0 3.5 2.5 0 1 1 7 0',
  books:'M12 6Q7 3 2 5v14q5-2 10 1 5-3 10-1V5q-5-2-10 1v14',pod:'M10 15q2-2 4 0l-1 6h-2ZM8 14a6 6 0 1 1 8 0m-11 3a10 10 0 1 1 14 0M11 10a1 1 0 1 1 2 0 1 1 0 1 1-2 0',
  list:'M3 5h17M3 10h9M3 15h6M16 18V9l5-1M16 18a3 2 0 1 1-6 0 3 2 0 1 1 6 0',phones:'M3 15v-3a9 9 0 0 1 18 0v3M3 13h4v7H5q-2 0-2-2Zm18 0h-4v7h2q2 0 2-2Z',
  stack:'M3 7h13v14H3ZM6 4h13v14M9 1h13v14',queue:'M3 4h18M3 10h18M3 16h12M3 21h12m3-4 4 2-4 2Z',
  gear:'M4 12a8 8 0 1 0 16 0 8 8 0 1 0-16 0M9 12a3 3 0 1 0 6 0 3 3 0 1 0-6 0M12 2v2m0 16v2M2 12h2m16 0h2M5 5l1 1m12 12 1 1M5 19l1-1M18 6l1-1',
  shuffle:'M3 6h3c6 0 6 12 12 12h3M3 18h3q2 0 4-3m4-6q2-3 4-3h3M18 3l3 3-3 3m0 6 3 3-3 3',
  people:'M8 12a4 4 0 1 1 0-8 4 4 0 0 1 0 8M1 21a7 7 0 0 1 14 0M16 5a4 4 0 0 1 0 7m1 3q5 0 5 6',
  disc:'M2 12a10 10 0 1 1 20 0 10 10 0 1 1-20 0M9 12a3 3 0 1 1 6 0 3 3 0 1 1-6 0',
  search:'M3 10a7 7 0 1 0 14 0 7 7 0 1 0-14 0m12 5 6 6',grid:'M3 3h7v7H3ZM14 3h7v7h-7ZM3 14h7v7H3ZM14 14h7v7h-7Z'
};
const solid = {prev:'M1 5h2v14H1zM3 12l10-7v14zm10 0 10-7v14z',next:'M21 5h2v14h-2zM21 12 11 5v14zm-10 0L1 5v14z',play:'M1 5v14l11-7zM14 5h3v14h-3zM20 5h3v14h-3z',playing:'M4 2v20l17-10z',pause:'M4 3h6v18H4zm10 0h6v18h-6z'};
function icon(name){return `<svg viewBox="0 0 24 24" aria-hidden="true" ${solid[name]?'fill="currentColor"':'fill="none" stroke="currentColor" stroke-width="1.85" stroke-linecap="round" stroke-linejoin="round"'}><path d="${solid[name]||icons[name]}"/></svg>`}
document.querySelectorAll('[data-icon]').forEach(i=>i.innerHTML=icon(i.dataset.icon));
const escapeHTML = value => String(value).replace(/[&<>"']/g,c=>`&#${c.charCodeAt(0)};`);
const finishes = [['Silver','#f3f3f2','#c4c4c3'],['Graphite','#606367','#27292b'],['Champagne','#fbe7c9','#c9aa82'],['Sky','#c4e0f0','#7ea4c3'],['Rose','#f5d4d1','#c38180']];
const views=['Playing','Home','Music','Picker'];
const menuRows={
  Home:['Music','Audiobooks','Podcasts','Playlists','Now Playing','Cover Flow','Shuffle Songs','Queue','Settings'],
  Music:['Cover Flow','Artists','Album Artists','Albums','Songs','Genres','Playlists','Explore'],
  Settings:['Appearance','Playback Speed','Audiobooks','Click Wheel','Language','Display & Motion','About'],
  Audiobooks:['The Glass Coast','A Field Guide to Stars','On the Divide','Blue Mountains','Northern Lights','The Long Road','Wild Water'],
  Podcasts:['Field Notes','Small Hours','Uncharted','Outside In','Sundays'],
  Library:['Slow Motion','Daylight','Atlas','Silver Lining','Blue Moon','Wildflower','Side Streets','Evening Light','In Transit']
};
const symbols={Music:'music',Audiobooks:'books',Podcasts:'pod',Playlists:'list','Now Playing':'phones','Cover Flow':'stack','Shuffle Songs':'shuffle',Queue:'queue',Settings:'gear',Artists:'people','Album Artists':'people',Albums:'disc',Songs:'music',Genres:'stack',Explore:'search',Appearance:'grid'};
// Each landscape remembers the two surfaces independently. Originals link them.
const storageKey='renew.theme.studio.v2';
const drafts=themes.map(t=>({...t}));
let saved=[];
try { saved=JSON.parse(localStorage.getItem(storageKey)||'[]'); } catch { /* Private storage can be disabled. */ }
const savedDefaults=new WeakMap();
for(const theme of saved){
  theme.playerMode??='Dark';
  theme.menuMode??=theme.playerMode;
  savedDefaults.set(theme,{...theme});
}
let look=drafts[0],view='Playing',tab='Themes',finish=0,playing=true,track=0,progress=38,rows={},stack=[];
let picker='Carousel',candidate=0,trial=false,customRow=-1,returnView='Playing';
let creating=false,creationName='',installChoice=null,base=null,beforeCreation=null,customImage=false;
const wrap=(n,len)=>(n%len+len)%len;
const button=(label,key,value,active=false)=>`<button data-${key}="${value}" class="${active?'on':''}" aria-pressed="${active}">${label}</button>`;
const catalog=()=>[...drafts,...saved];
function previewScreen(){
  if(view!=='Picker'||!trial)return view;
  const field=deviceOptions(catalog()[candidate])[customRow][0];
  return ['menuMode','selection','dense'].includes(field)?'Home':'Playing';
}
function activeMode(p){
  if(view==='Picker'&&trial){
    const field=deviceOptions(p)[customRow][0];
    if(field==='day')return 'Light';
    if(field==='night')return 'Dark';
  }
  return previewScreen()==='Playing'?p.playerMode:p.menuMode;
}
function colors(p,mode=activeMode(p)){
  return mode==='Dark'?[p.dark,p.night]:[p.light,p.day];
}
function dots(p){
  const [bg,accent]=colors(p);
  return `<span class="dots"><i style="background:${bg}"></i><i style="background:color-mix(in srgb,${bg},${accent} 40%)"></i><i style="background:${accent}"></i></span>`;
}
function printStyle(p){
  const [bg,accent]=colors(p);
  return p.image?`--print:url('${p.image}')`:
    `--print:repeating-radial-gradient(ellipse at 115% 140%,transparent 0 9%,${accent}26 9.5% 17%),linear-gradient(135deg,${bg},color-mix(in srgb,${bg},${accent} 55%))`;
}
let noticeTimer;
function notice(message){
  const toast=$('#toast');toast.textContent=message;toast.classList.add('show');clearTimeout(noticeTimer);
  noticeTimer=setTimeout(()=>toast.classList.remove('show'),2300);
}
function store(){
  try {localStorage.setItem(storageKey,JSON.stringify(saved.map(t=>savedDefaults.get(t))));return true;}
  catch {notice('Local storage unavailable. Saved for this session only.');return false;}
}
function card(t,index=-1){
  const custom=index>=0,selected=t===look;
  const title=escapeHTML(t.name);
  const picture=`<div class="print" style="${printStyle(t)}">${selected?`<span class="tick">${icon('check')}</span>`:''}</div>`;
  const tile=`<button class="card ${selected?'on':''}" aria-pressed="${selected}" data-theme="${custom?themes.length+index:t.id}">${picture}<div class="name"><span>${title}</span>${dots(t)}</div></button>`;
  return custom?`<div class="savedWrap">${tile}<button class="remove" aria-label="Delete ${title}" data-delete="${index}">${icon('close')}</button></div>`:tile;
}
function choices(title,key,values){
  return `<div class="field">${title}<div class="choices">${values.map(v=>button(v,key,v,v===look[key])).join('')}</div></div>`;
}
function section(title){return `<div class="subhead"><h3>${title}</h3></div>`}
const quickColors={
  Dark:{'#ffffff':'White','#ffc17a':'Apricot','#ff978d':'Coral','#f39fc7':'Rose','#d0aeff':'Lilac','#90d9ff':'Sky','#81f5ca':'Mint','#d3ed79':'Lime'},
  Light:{'#101010':'Ink','#763408':'Copper','#982f17':'Brick','#8c184a':'Berry','#532389':'Violet','#0b447d':'Ocean','#094c40':'Pine','#355416':'Moss'}
};
// The theme shade is a choice, not just the starting value of a mutable draft.
function themeDefaults(p){return savedDefaults.get(p)??themes[p.id];}
function themeAccent(p,key){return themeDefaults(creating&&p===look?base:p)[key];}
function accentChoices(p,key){
  const choices=new Set([themeAccent(p,key)]);
  if(p.picked?.[key])choices.add(p.picked[key]);
  for(const color of Object.keys(key==='day'?quickColors.Light:quickColors.Dark))choices.add(color);
  return [...choices];
}
const accentNames={
  ...quickColors.Dark,...quickColors.Light,
  ...Object.fromEntries(themeCatalog.flatMap(t=>[[t.night,t.nightName],[t.day,t.dayName]]))
};
const hueNames=['Red','Orange','Yellow','Lime','Green','Mint','Cyan','Azure','Blue','Violet','Magenta','Rose'];
function accentName(hex){
  if(accentNames[hex])return accentNames[hex];
  // Custom colors keep their exact value; only their label follows the hue.
  const rgb=parseInt(hex.slice(1),16),r=rgb>>16,g=rgb>>8&255,b=rgb&255;
  const max=Math.max(r,g,b),min=Math.min(r,g,b),range=max-min;
  if(range<15)return max<40?'Black':max>235?'White':max<100?'Charcoal':max>175?'Silver':'Gray';
  const hue=max===r?(g-b)/range:max===g?2+(b-r)/range:4+(r-g)/range;
  const shade=max+min<180?'Deep ':max+min>355?'Pale ':'';
  return shade+hueNames[wrap(Math.round(hue*2),12)];
}
function colorLabel(key,value){
  return key==='day'||key==='night'?accentName(value):value.toUpperCase();
}
function colorField(title,key){return `<div class="field">${title}<label><span>${colorLabel(key,look[key])}</span><input aria-label="${title}" type="color" data-color="${key}" value="${look[key]}"></label></div>`}
function modeButtons(current,key='mode'){
  return ['Light','Dark'].map(m=>button(`<i>${icon(m==='Light'?'sun':'moon')}</i><span>${m}</span>`,key,m,current===m)).join('');
}
function modeControls(){
  if(!look.image)return `<div class="field">Mode<div class="choices">${modeButtons(look.menuMode)}</div></div>`;
  return `<div class="field">Player mode<div class="choices">${modeButtons(look.playerMode,'player')}</div></div>
    <div class="field">Menu mode<div class="choices">${modeButtons(look.menuMode,'menus')}</div></div>`;
}
function colorControls(){
  const mode=activeMode(look),dark=mode==='Dark',bg=dark?'dark':'light',ac=dark?'night':'day';
  const [original,...accents]=accentChoices(look,ac);
  return modeControls()+
    colorField(`${mode} background`,bg)+colorField(`${mode} accent`,ac)+
    `<div class="field">Theme accent<button class="boxed theme-accent" data-accent="${original}" aria-pressed="${look[ac]===original}" aria-label="Theme accent ${accentName(original)}"><i style="background:${original}"></i>${accentName(original)}${look[ac]===original?icon('check'):''}</button></div>`+
    `<div class="field">Quick colors<div class="chips">${accents.map(c=>`<button class="swatch ${look[ac]===c?'on':''}" style="--chip:${c}" title="${accentName(c)}" aria-label="Accent ${accentName(c)}" aria-pressed="${look[ac]===c}" data-accent="${c}"></button>`).join('')}</div></div>`;
}
function layoutControls(){
  return choices('Layout','layout',['Poster','Split'])+
    (look.image?'<div class="field">Backdrop<span class="muted">Scenery</span></div>':choices('Backdrop','backdrop',['Solid','Blur']))+
    choices('Highlight','selection',['Fill','Tint'])+
    `<label class="field">Compact rows<input type="checkbox" data-toggle="dense" ${look.dense?'checked':''}></label>`;
}
function summary(t,subtitle){
  return `<div class="toolTitle"><div class="print" style="${printStyle(t)}"></div><div><h2>${escapeHTML(t.name)}</h2><p class="note">${subtitle}</p></div></div>`;
}
function customize(){
  return `<div class="line">${summary(look,look.image?'Landscape':'Original')}<button class="boxed" data-tab="Themes">Change theme</button></div>`+
    colorControls()+section('Player & menus')+layoutControls()+
    '<p class="note">Save the full look in this browser. Palette export contains the dark and light color pairs only.</p>';
}
function installer(){
  const heading='<div class="install-heading">RenewOS Installer <span>Appearance preview</span></div>';
  if(installChoice&&!creating){
    return heading+`<h2>Theme selected</h2><div class="install-card">${summary(installChoice,`${installChoice.layout} · ${installChoice.backdrop} · ${installChoice.playerMode} player · ${installChoice.menuMode} menus`)}</div>
      <p class="note">Both palettes are included in this mock selection. Nothing has been installed or written to a device.</p>
      <button class="boxed" data-install="change">Change theme</button>`;
  }
  const source=`<label class="field">${creating?'Start with':'Theme'}<select id="base">${catalog().map((t,i)=>`<option value="${i}" ${t===(creating?base:look)?'selected':''}>${escapeHTML(t.name)}</option>`).join('')}</select></label>`;
  if(!creating) return heading+`<h2>Choose your theme</h2><p class="note">Use a preset or design your own before installation.</p>
    <div class="install-card">${summary(look,look.image?'Landscape':'Original')}${source}${modeControls()}</div>
    <button class="create" data-install="create"><b>+</b>Create theme</button>
    <div class="dialog-actions"><button class="primary" data-install="use">Use this theme</button></div>`;
  return heading+`<div class="line"><h2>Create theme</h2><button data-install="cancel">Cancel</button></div>
    <label class="field">Name<input id="creationName" maxlength="30" value="${escapeHTML(creationName)}" placeholder="My theme"></label>
    ${source}<div class="field">Artwork<div class="chips">${customImage?'<button data-install="remove">Remove</button>':''}<label class="boxed upload">${customImage?'Replace':'Choose'} image<input id="upload" type="file" accept="image/png,image/jpeg,image/webp"></label></div></div>
    <p class="note">Choose a mode to preview its colors. Both palettes and your mode choices are saved.</p>
    ${colorControls()}${layoutControls()}
    <div class="dialog-actions"><button class="primary" data-install="use">Save &amp; use theme</button></div>`;
}
function editor(){
  $('#tabs').innerHTML=['Themes','Customize','Saved','Installer'].map(k=>button(k+(k==='Saved'?` <span class="badge">${saved.length}</span>`:''),'tab',k,k===tab)).join('');
  const grid=items=>`<div class="grid">${items.map(t=>card(t)).join('')}</div>`;
  if(tab==='Themes'){
    $('#options').innerHTML=`<div class="line"><h2>Landscapes</h2><button class="boxed" data-install="create">+ Create theme</button></div>`+
      grid(drafts.filter(t=>t.image))+section('RenewOS originals')+grid(drafts.filter(t=>!t.image));
  }else if(tab==='Customize') $('#options').innerHTML=customize();
  else if(tab==='Installer') $('#options').innerHTML=installer();
  else $('#options').innerHTML=saved.length?`<div class="line"><h2>Saved themes</h2></div><div class="grid">${saved.map((s,i)=>card(s,i)).join('')}</div><p class="note">Available in this browser.</p>`:
    `<div class="empty">${icon('bookmark')}<h2>Save your favorites</h2><p class="note">Keep custom looks here to compare them later.</p><button class="boxed" data-tab="Themes">Browse themes</button></div>`;
}
function pickerImage(t,i,selected,label){
  return `<div class="pcard ${selected?'sel':''}" style="${printStyle(t)}" data-pick="${i}">${label?`<span>${escapeHTML(t.name)}</span>`:''}</div>`;
}
function deviceOptions(p){
  const modes=['Light','Dark'];
  return [
    ['layout','Layout',['Poster','Split']],
    ...(p.image?[['playerMode','Player mode',modes],['menuMode','Menu mode',modes]]:
      [['backdrop','Backdrop',['Solid','Blur']],['menuMode','Mode',modes]]),
    ['day','Light accent',accentChoices(p,'day')],
    ['night','Dark accent',accentChoices(p,'night')],
    ['selection','Highlight',['Fill','Tint']],
    ['dense','Compact rows',[false,true]]
  ];
}
function pickerFooter(p,label){
  const light=p.menuMode==='Light';
  const target=light?'Dark':'Light';
  return `<div class="pfoot"><button id="pickerPlay">${icon('playing')}${label}</button>
    <button id="pickerStep">${icon(light?'next':'prev')}${target}${p.image?' menus':''}</button></div>`;
}
function deviceEditor(p){
  const fields=deviceOptions(p).map(([key,label],i)=>{
    let value=p[key];
    if(key==='dense')value=value?'On':'Off';
    if(key==='day'||key==='night')value=`${value===themeAccent(p,key)?'Theme · ':''}<i class="accent-sample" style="background:${value}"></i>${accentName(value)}`;
    return `<button data-option="${i}" class="row ${i===customRow?'sel':''}">${label}<em>${value}</em></button>`;
  }).join('');
  return `<div class="picker"><div class="phead">Customize<small>${escapeHTML(p.name)}</small></div>
    <div class="device-editor">${fields}</div>${pickerFooter(p,'Preview')}</div>`;
}
function pickerBody(){
  const all=catalog(),t=all[candidate],N=all.length;
  if(customRow>=0)return deviceEditor(t);
  let body;
  if(picker==='Carousel') body=`<div class="carousel">${[-1,0,1].map(n=>{const i=wrap(candidate+n,N);return pickerImage(all[i],i,!n,false)}).join('')}</div><div class="pickname"><span>${escapeHTML(t.name)}</span>${dots(t)}</div>`;
  else if(picker==='Grid') {
    const start=Math.min(N-6,6*Math.floor(candidate/6));
    body=`<div class="pgrid">${all.slice(start,start+6).map((a,j)=>pickerImage(a,j+start,j+start===candidate,true)).join('')}</div>`;
  } else {
    const start=Math.max(0,Math.min(N-5,candidate-2));
    body=`<div class="picklist">${all.slice(start,start+5).map((a,j)=>`<div class="row ${j+start===candidate?'sel':''}" data-pick="${j+start}"><div class="mini" style="${printStyle(a)}"></div><span>${escapeHTML(a.name)}</span>${dots(a)}</div>`).join('')}</div>`;
  }
  const badge=`<button id="pickerMode">${icon(t.menuMode==='Light'?'sun':'moon')}${t.menuMode}</button>`;
  return `<div class="picker"><div class="phead">Themes${badge}<small>${candidate+1} / ${N}</small></div>${body}${pickerFooter(t,'Customize')}</div>`;
}
function listBody(p,screen){
  const list=menuRows[screen],index=rows[screen]||0,n=p.dense?8:7,start=Math.max(0,index-n+1);
  const details=screen==='Audiobooks'?['43%','12%','100%','0%','71%','36%','0%']:[];
  return `<div class="list ${p.dense?'dense':''}">${list.slice(start,start+n).map((label,i)=>{
    const id=i+start;
    return `<div class="row ${id===index?'sel':''} ${p.selection==='Fill'?'fill':''}">${icon(symbols[label]||'music')}${label}${details[id]?`<em>${details[id]}</em>`:''}</div>`;
  }).join('')}</div>`;
}
function playingBody(p){
  const title=menuRows.Library[track],artist=['Velvet Coast','Briar','Sundial','Linden'][track%4];
  const layout=p.layout.toLowerCase();
  const stamp=sec=>`${Math.floor(sec/60)}:${String(sec%60).padStart(2,'0')}`;
  const elapsed=Math.round(progress*2.68);
  const cover=`<div class="album ${p.layout==='Poster'?'tiny':''}"></div>`;
  return `<div class="${layout}"><div class="track">${cover}<div><strong>${title}</strong><small>${artist}</small></div></div><div class="timeline"><div class="rail dot"><b style="width:${progress}%"></b></div><div class="times"><span>${stamp(elapsed)}</span><span>−${stamp(268-elapsed)}</span></div></div></div>`;
}
function render(){
  const picking=view==='Picker',p=picking?catalog()[candidate]:look;
  const screen=previewScreen(),mode=activeMode(p),[bg,accent]=colors(p,mode);
  const fg=mode==='Dark'?'#fff':'#121315';
  const lcd=$('#lcd');
  const albumArt=themes[[14,6,11,2,10,8,4,7,16][track]].image;
  lcd.style.cssText=`--bg:${bg};--fg:${fg};--accent:${accent};--secondary:color-mix(in srgb,${accent} 62%,${fg});--pill:color-mix(in srgb,${accent} 19%,${bg});--cover:url('${albumArt}')`;
  const bar=`<div class="bar"><i>${icon(playing?'playing':'pause')}</i><span class="time">9:41</span><span class="battery"></span></div>`;
  const body=screen==='Picker'?pickerBody():screen==='Playing'?playingBody(p):listBody(p,screen);
  lcd.innerHTML=`<div class="screen">${bar}${body}</div>`;
  const el=lcd.firstElementChild;
  if(screen==='Playing'&&p.backdrop!=='Solid') {
    const shade=bg.match(/\w\w/g).map(hex=>parseInt(hex,16)).join(',');
    const veil=p.layout==='Split' ? .63 : .04;
    const gradient=`linear-gradient(rgba(${shade},.35),rgba(${shade},${veil}) 25%,rgba(${shade},${veil}) 46%,rgba(${shade},.82) 79%,rgba(${shade},.95))`;
    if(p.backdrop==='Blur') {
      el.insertAdjacentHTML('afterbegin',`<div style="position:absolute;inset:-12%;background:var(--cover) center/cover;filter:blur(12px);z-index:-2"></div><div style="position:absolute;inset:0;background:${gradient};z-index:-1"></div>`);
    } else el.style.backgroundImage=`${gradient},url('${p.image}')`;
  }
  $('#screens').innerHTML=views.map(k=>button(k==='Playing'?'Now Playing':k,'view',k,view===k)).join('');
  $('#modes').innerHTML=modeButtons(mode);
  $('#modes').setAttribute('aria-label',screen==='Playing'?'Player mode':'Menu mode');
  $('#prev').setAttribute('aria-label',picking?'Light mode':'Previous');
  $('#next').setAttribute('aria-label',picking?'Dark mode':'Next');
  $('#shells').setAttribute('aria-label',picking?'Picker layout':'Player finish');
  $('#shells').innerHTML=picking?`<div class="segment">${['Carousel','Grid','List'].map(k=>button(k,'picker',k,k===picker)).join('')}</div>`:finishes.map(([name,a,b],i)=>`<button class="${i===finish?'on':''}" data-finish="${i}" style="--chip:linear-gradient(135deg,${a},${b})" title="${name}" aria-label="${name} finish" aria-pressed="${finish===i}"></button>`).join('');
  $('#tips').textContent=picking?(trial?'Menu to return':customRow>=0?'Scroll to browse  ·  Center to change  ·  Menu to return':'Scroll to browse  ·  Menu to go back'):screen==='Playing'?'Scroll to seek  ·  Center for picker  ·  Menu for Home':'Scroll to browse  ·  Center to select  ·  Menu to go back';
  $('#play').setAttribute('aria-label',picking?(trial?'Back to customization':customRow>=0?'Preview theme':'Customize theme'):'Play or pause');
  $('#center').setAttribute('aria-label',picking&&customRow>=0?'Change option':'Center');
}
function changeView(v){
  if(v==='Picker'&&view!=='Picker'){
    returnView=view;candidate=catalog().indexOf(creating?base:look);
  }
  trial=false;customRow=-1;
  view=v;render();editor();
}
function apply(p){
  if(creating){
    base=p;
    look={...base};
    customImage=false;
  }else look=p;
  if(view==='Picker'){candidate=catalog().indexOf(p);trial=false;customRow=-1;}
  render();editor();
}
function setMode(next,surface){
  if(surface==='player')view='Playing';
  if(surface==='menus'&&['Playing','Picker'].includes(view))view='Home';
  const p=view==='Picker'?catalog()[candidate]:look;
  const player=previewScreen()==='Playing';
  if(!p.image||player)p.playerMode=next;
  if(!p.image||!player)p.menuMode=next;
  render();editor();
}
function turn(delta){
  if(view==='Picker'&&trial)return;
  if(view==='Picker'&&customRow>=0)customRow=wrap(customRow+delta,deviceOptions(catalog()[candidate]).length);
  else if(view==='Picker')candidate=wrap(candidate+delta,themes.length+saved.length);
  else if(view==='Playing')progress=Math.max(0,Math.min(100,progress+delta*2));
  else rows[view]=wrap((rows[view]||0)+delta,menuRows[view].length);
  render();
}
function step(delta){
  if(view==='Picker')return setMode(delta<0?'Light':'Dark');
  if(view!=='Playing')return turn(delta);
  track=wrap(track+delta,menuRows.Library.length);progress=0;render();
}
function center(){
  if(view==='Picker'){
    if(trial){trial=false;render();return;}
    const p=catalog()[candidate];
    if(customRow>=0){
      const [key,,values]=deviceOptions(p)[customRow];
      const next=values[(values.indexOf(p[key])+1)%values.length];
      if(key==='menuMode')return setMode(next);
      p[key]=next;
      render();editor();return;
    }
    view=returnView;apply(p);notice(`${look.name} applied to preview`);return;
  }
  if(view==='Playing')return changeView('Picker');
  const index=rows[view]||0,item=menuRows[view][index];
  if(item==='Appearance')return changeView('Picker');
  if(view==='Settings'){notice('Choose Appearance to try the theme picker.');return;}
  stack.push(view);
  if(['Library','Audiobooks','Podcasts'].includes(view)||item==='Shuffle Songs'){
    track=item==='Shuffle Songs'?wrap(track+4,9):index;progress=0;playing=true;changeView('Playing');
  }else changeView(menuRows[item]?item:item==='Now Playing'?'Playing':'Library');
}
function menu(){
  if(view==='Picker'){
    if(trial)trial=false;
    else if(customRow>=0)customRow=-1;
    else return changeView(returnView);
    render();editor();return;
  }
  changeView(stack.pop()||'Home');
}
function play(){
  if(view==='Picker'){
    if(customRow<0)customRow=0;
    else trial=!trial;
    render();editor();return;
  }
  playing=!playing;
  render();
}
const wheel=$('#wheel');
let angle=null,carry=0,dragged=false;
function angleAt(e){const r=wheel.getBoundingClientRect();return Math.atan2(e.clientY-r.top-r.height/2,e.clientX-r.left-r.width/2)}
wheel.onpointerdown=e=>{angle=angleAt(e);carry=0;dragged=false;};
wheel.onpointermove=e=>{
  if(angle===null)return;
  const next=angleAt(e),delta=next-angle;angle=next;
  carry+=Math.atan2(Math.sin(delta),Math.cos(delta));
  const steps=Math.trunc(carry/.36);
  if(steps){dragged=true;wheel.setPointerCapture(e.pointerId);turn(steps);carry-=steps*.36;}
};
window.addEventListener('pointerup',()=>angle=null);
window.addEventListener('pointercancel',()=>angle=null);
wheel.onclick=e=>{if(dragged&&e.detail)return;const id=e.target.closest('button')?.id;({menu,center,prev:()=>step(-1),next:()=>step(1),play})[id]?.();};
let wheelDelta=0,lastWheel=0;
$('#device').addEventListener('wheel',e=>{
  e.preventDefault();if(e.timeStamp-lastWheel>200)wheelDelta=0;lastWheel=e.timeStamp;
  wheelDelta+=e.deltaY*(e.deltaMode?16:1);if(Math.abs(wheelDelta)>=45){turn(Math.sign(wheelDelta));wheelDelta=0;}
},{passive:false});
window.addEventListener('keydown',e=>{
  if($('#modal').open||e.target.matches('input,select')||e.altKey||e.metaKey||e.ctrlKey)return;
  if(e.target.matches('button')&&(e.key==='Enter'||e.key===' '))return;
  const action={ArrowDown:()=>turn(1),ArrowUp:()=>turn(-1),ArrowLeft:()=>step(-1),ArrowRight:()=>step(1),' ':play,Enter:center,Escape:menu}[e.key];
  if(action){e.preventDefault();action();}
});
$('#screens').onclick=e=>{const v=e.target.closest('button')?.dataset.view;if(v){stack=[];changeView(v);}};
$('#shells').onclick=e=>{
  const b=e.target.closest('button');if(!b)return;
  if(b.dataset.picker){picker=b.dataset.picker;trial=false;customRow=-1;render();editor();return;}
  finish=Number(b.dataset.finish);const [,a,bg]=finishes[finish];
  $('#device').style.setProperty('--metal',`linear-gradient(104deg,${bg},${a} 19%,${bg} 110%)`);
  $('#device').classList.toggle('dark',finish===1);render();
};
$('#modes').onclick=e=>{
  const b=e.target.closest('[data-mode]');
  if(b)setMode(b.dataset.mode);
};
$('#lcd').onclick=e=>{
  if(e.target.closest('#pickerMode,#pickerStep'))return setMode(catalog()[candidate].menuMode==='Light'?'Dark':'Light');
  if(e.target.closest('#pickerPlay'))return play();
  const option=e.target.closest('[data-option]');
  if(option){customRow=Number(option.dataset.option);return center();}
  const pick=e.target.closest('[data-pick]');
  if(pick){
    const id=Number(pick.dataset.pick);
    if(candidate===id)center();else{candidate=id;render();}
  }
};
function changeSetting(key,value){
  if(view==='Picker')view=returnView;
  if(['layout','backdrop'].includes(key))view='Playing';
  if(['selection','dense'].includes(key)&&view==='Playing')view='Home';
  look[key]=value;render();editor();
}
function selectTab(next){
  if(creating&&next!=='Installer'){look=beforeCreation;creating=false;}
  if(next==='Installer'||next==='Customize'){
    if(view==='Picker')view=returnView;
    if(next==='Installer')installChoice=null;
  }
  tab=next;$('.editor').scrollTop=0;render();editor();
}
function saveCopy(name){
  const copy={...look,name,picked:undefined};
  savedDefaults.set(copy,{...copy});
  saved.unshift(copy);
  if(store())notice('Theme saved');
  return copy;
}
function installAction(action){
  if(action==='create'){
    creating=true;customImage=false;creationName='';
    beforeCreation=base=look;look={...base};view='Playing';
  }else if(action==='cancel'){
    creating=false;look=beforeCreation;
  }else if(action==='remove'){
    customImage=false;look.image=base.image;look.backdrop=base.backdrop;
    if(!look.image)look.playerMode=look.menuMode;
    render();editor();return;
  }else if(action==='use'){
    if(creating){
      if(!creationName.trim()){
        $('#creationName').focus();notice('Name your theme first');return;
      }
      look=saveCopy(creationName.trim());
      creating=false;
    }
    installChoice={...look};
    $('.editor').scrollTop=0;render();editor();return;
  }
  selectTab('Installer');
}
async function importImage(file){
  const draft=look;
  const image=new Image(),url=URL.createObjectURL(file);
  try{
    image.src=url;
    await image.decode();
    if(!creating||draft!==look)return;
    const canvas=document.createElement('canvas');
    canvas.width=640;canvas.height=480;
    const scale=Math.max(640/image.naturalWidth,480/image.naturalHeight);
    const w=image.naturalWidth*scale,h=image.naturalHeight*scale;
    canvas.getContext('2d').drawImage(image,(640-w)/2,(480-h)/2,w,h);
    draft.image=canvas.toDataURL('image/jpeg',.9);
    draft.backdrop='Scenery';customImage=true;
    view='Playing';render();editor();
  }catch{notice('Could not open this image. Try a JPEG, PNG or WebP.');}
  finally{URL.revokeObjectURL(url);}
}
$('.editor').onclick=e=>{
  const b=e.target.closest('button');if(!b)return;
  const [key,value]=Object.entries(b.dataset)[0];
  if(key==='tab')selectTab(value);
  else if(key==='theme')apply(catalog()[Number(value)]);
  else if(key==='delete')openDialog('delete',Number(value));
  else if(['mode','player','menus'].includes(key))setMode(value,key);
  else if(key==='install')installAction(value);
  else if(key==='accent')changeSetting(activeMode(look)==='Dark'?'night':'day',value);
  else changeSetting(key,value);
};
$('.editor').oninput=e=>{
  const field=e.target;
  if(field.id==='creationName')creationName=field.value;
  if(field.dataset.toggle)changeSetting(field.dataset.toggle,field.checked);
  if(field.dataset.color){
    look[field.dataset.color]=field.value;
    if(['day','night'].includes(field.dataset.color))
      look.picked={...look.picked,[field.dataset.color]:field.value};
    field.previousElementSibling.textContent=colorLabel(field.dataset.color,field.value);
    if(view==='Picker')view=returnView;
    render();
  }
};
$('.editor').onchange=e=>{
  if(e.target.id==='base')apply(catalog()[Number(e.target.value)]);
  if(e.target.id==='upload'&&e.target.files.length)importImage(e.target.files[0]);
  if(e.target.dataset.color)editor();
};
$('#reset').onclick=()=>{
  if(creating)apply(base);
  else{
    Object.assign(look,themeDefaults(look),{picked:undefined});
    apply(look);
  }
  notice('Theme reset');
};

// RNP1 uses the same RGB565 rounding and selected-row contrast check as
// tools/build_renew_style.py. Only the two color pairs go on the player.
function rgb565(hex){
  const v=parseInt(hex.slice(1),16);
  return (v>>8&0xf800)|(v>>5&0x7e0)|(v>>3&31);
}
function luminance(bg,accent,alpha) {
  let result=5000000;
  for(const [shift,mask,weight] of [[11,31,2126],[5,63,7152],[0,31,722]]){
    const a=(bg>>shift)&mask,b=(accent>>shift)&mask;
    const c=((a*(32-alpha)+b*alpha)>>5)/mask;
    result+=weight*Math.round(10000*(c<=.04045?c/12.92:((c+.055)/1.055)**2.4));
  }
  return result;
}
function contrast(bg,accent,light) {
  const l=a=>luminance(rgb565(bg),rgb565(accent),a);
  return light?Math.min(l(0),l(6))/Math.max(l(27),l(32)):Math.min(l(27),l(32))/Math.max(l(0),l(6));
}
function exportPalette(){
  const data=new Uint8Array(20),view=new DataView(data.buffer);
  data.set([82,78,80,49,8]);
  ['dark','night','light','day'].forEach((key,i)=>view.setUint16(12+2*i,rgb565(look[key]),true));
  let crc=-1;
  for(const byte of data.subarray(12)){
    crc^=byte;
    for(let i=0;i<8;i++)crc=(crc>>>1)^((crc&1)?0xedb88320:0);
  }
  view.setUint32(8,~crc,true);
  const a=document.createElement('a');
  a.href=URL.createObjectURL(new Blob([data],{type:'application/octet-stream'}));
  a.download=(creating?creationName:look.name).replace(/[^a-z0-9 _-]/gi,'').trim()||'RenewOS';
  a.download+='.rnp';a.click();setTimeout(()=>URL.revokeObjectURL(a.href),1000);
}
const modal=$('#modal');
function openDialog(action,index){
  const title=escapeHTML(creating?creationName:look.name);
  let body,confirm,disabled=false;
  if(action==='save'){
    body=`<h2>Save theme</h2><p>Keep a copy of your colors, menus and player layout in this browser.</p><input aria-label="Theme name" placeholder="Theme name" maxlength="30" required pattern=".*\\S.*" value="${title}">`;
    confirm='Save theme';
  }else if(action==='delete'){
    body=`<h2>Delete theme?</h2><p>Remove “${escapeHTML(saved[index].name)}” from this browser’s saved themes?</p>`;confirm='Delete';
  }else{
    const checks=[['Dark',contrast(look.dark,look.night,false)],['Light',contrast(look.light,look.day,true)]];
    const fail=checks.find(([,ratio])=>ratio<4.5);
    body='<h2>Export palette</h2><p>RenewOS supports background and accent colors in both modes. Illustrations, picker designs and layout changes are preview concepts only.</p>'+
      checks.map(([name,ratio])=>`<div class="field ${ratio<4.5?'bad':''}">${name} · text contrast<span>${ratio.toFixed(2)}:1</span></div>`).join('')+
      (fail?`<p class="bad">Use Customize to increase ${fail[0].toLowerCase()} mode contrast to at least 4.5:1.</p>`:'<p>Copy the .rnp file to <b>/Reprise/Data/Extensions/renewos/Styles/</b>, eject, then select it in Settings → Custom Style → Palette.</p>');
    confirm='Download .rnp';disabled=!!fail;
  }
  $('#formBody').innerHTML=body;$('#confirm').textContent=confirm;$('#confirm').disabled=disabled;
  if(disabled){
    const fix=document.createElement('button');
    fix.className='boxed';fix.textContent='Adjust contrast';fix.type='button';
    fix.onclick=()=>{
      for(const [bg,ac,light] of [['dark','night',false],['light','day',true]]){
        for(let i=0;i<32&&contrast(look[bg],look[ac],light)<4.5;i++){
          for(const key of [bg,ac]){
            const target=(key===bg)===light?255:0;
            look[key]='#'+look[key].match(/\w\w/g).map(hex=>{
              const channel=parseInt(hex,16);
              return (channel+Math.sign(target-channel)*Math.min(8,Math.abs(target-channel))).toString(16).padStart(2,'0');
            }).join('');
          }
        }
      }
      modal.close();render();editor();openDialog('export');
    };
    $('#formBody').appendChild(fix);
  }
  modal.returnValue='';modal.showModal();
  if(action==='save')modal.querySelector('input').select();
  modal.onclose=()=>{
    if(modal.returnValue!=='confirm')return;
    if(action==='export'){exportPalette();return;}
    if(view==='Picker')view=returnView;
    if(action==='save'){
      const copy=saveCopy(modal.querySelector('input').value.trim());
      if(!creating)look=copy;
    }else{
      const [removed]=saved.splice(index,1);
      if(look===removed)look=drafts[removed.id];
      store();
    }
    render();editor();
  };
}
$('#save').onclick=()=>openDialog('save');
$('#export').onclick=()=>openDialog('export');
render();editor();
