/* What can be put on a key or a knob, and what happens to the settings when it is put, moved or taken away (REQ-0070).
 * Nothing here knows the page: only settings objects (docs: README, config.json) go in and out. Tested by components/webui/test/test_place.js.
 *
 * A function has {id, cat, t, name, icon, label}. t:'k' = something that is pressed: {key, press, rotate: where it makes sense; action()}.
 * t:'n' = something that is turned: {turn(): the fields of a knob}. */
const CATS={music:['音楽','#4ade80','music'],pc:['パソコン','#60a5fa','monitor'],home:['家の機器','#fbbf24','house'],page:['ページ','#d4d4d8','layers'],script:['スクリプト','#d4d4d8','terminal']};
/* What a service offers comes from the firmware (GET /api/services). Here: the group, and for each operation / mode the name in this page, the
 * icon and the text on the device. Anything that is not here is offered as well, with the label of the firmware. toggle: on/off is shown. */
const LOOK={spotify:{cat:'music',
 ops:{play_pause:['再生 / 一時停止','play','Play',1],play:['再生','play','Play'],pause:['一時停止','pause','Pause'],next:['次の曲','skip-forward','Next'],prev:['前の曲','skip-back','Prev'],
  volume_up:['音量を上げる','volume-2','Vol +'],volume_down:['音量を下げる','volume-1','Vol -'],volume_set:['音量を決めた値にする','volume-1','Volume'],shuffle:['シャッフル','shuffle','Shuffle',1],repeat:['リピート','repeat','Repeat',1],
  play_track:['決めた曲を再生','music','Song'],play_playlist:['決めたプレイリストかアルバムを再生','list-music','Playlist'],transfer_device:['決めた機器で再生','speaker','Speaker'],now_playing:['再生中の曲のジャケット','image',''],track_list_page:['曲の一覧を開く','list-music','Tracks']},
 modes:{volume:['音量','volume-2'],track:['曲送り','skip-forward'],playlist:['プレイリストを選ぶ','list-music'],song:['プレイリストの曲を選ぶ','music'],device:['再生する機器を選ぶ','speaker'],seek:['早送り・巻き戻し','timer']}}};
const has=(o,k)=>Object.prototype.hasOwnProperty.call(o||{},k), clone=x=>JSON.parse(JSON.stringify(x));
/* the services with the names above: so the list, the forms and the picture call a thing the same */
function named(svc){const name=(l,look)=>l.map(x=>has(look,x.id)?{...x,label:look[x.id][0]}:x);
 return svc.map(s=>has(LOOK,s.id)?{...s,ops:name(s.ops,LOOK[s.id].ops),modes:name(s.modes,LOOK[s.id].modes)}:s);}
const catOf=(id,svc)=>{if(has(CATS,id))return CATS[id];const s=(svc||[]).find(x=>'svc:'+x.id===id);return [s?s.name:id,'#d4d4d8','globe'];};
const pageTurn=d=>({type:'page',delta:d}), pcKeys=(...keys)=>({type:'pc',cmd:'hotkey',keys}), pcMedia=action=>({type:'pc',cmd:'media',action});
/* mod: the key for shortcuts of the computer in front of the user ('cmd' or 'ctrl') */
function fnList(svc,mod){const l=[],k=(cat,id,name,icon,label,action,more)=>l.push({id,cat,t:'k',name,icon,label,key:true,press:true,rotate:false,action:()=>clone(action),...more}),
  n=(cat,id,name,icon,label,turn)=>l.push({id,cat,t:'n',name,icon,label,turn:()=>clone(turn)});
 for(const s of svc){const look=has(LOOK,s.id)?LOOK[s.id]:{},cat=look.cat||'svc:'+s.id,of=(o,id)=>has(o,id)?o[id]:[];
  for(const o of s.ops){const v=of(look.ops,o.id);k(cat,'op:'+s.id+':'+o.id,o.label,v[1]||'globe',v[2]===undefined?s.name.slice(0,12):v[2],{type:'service',service:s.id,op:o.id},{toggle:!!v[3],key:o.inputs.includes('key'),press:o.inputs.includes('press'),rotate:o.inputs.includes('rotate')});}
  /* in the order of LOOK: what is used most comes first */
  const at=id=>{const i=Object.keys(look.modes||{}).indexOf(id);return i<0?99:i;};
  for(const m of [...s.modes].sort((a,b)=>at(a.id)-at(b.id)))n(cat,'dial:'+s.id+':'+m.id,m.label,of(look.modes,m.id)[1]||'globe','',{dial:{type:'service_dial',service:s.id,modes:[{mode:m.id}]}});}
 k('pc','pc:hotkey','ショートカットキー','keyboard','Key',pcKeys(),{rotate:true});k('pc','pc:launch','アプリかページを開く','square-plus','Open',{type:'pc',cmd:'launch',open:''});k('pc','pc:text','決めた文を入力','keyboard','Text',{type:'pc',cmd:'text',text:''});
 k('pc','pc:mute','パソコンの消音','volume-x','Mute',pcMedia('mute'),{toggle:true});k('pc','pc:media','パソコンの再生と音量','monitor-speaker','Media',pcMedia('play_pause'),{rotate:true});k('pc','pc:run','パソコンに登録した操作','terminal','Run',{type:'pc',cmd:'run',id:''});
 n('pc','turn:pcvol','パソコンの音量','monitor-speaker','PC vol',{cw:pcMedia('vol_up'),ccw:pcMedia('vol_down')});n('pc','turn:pczoom','拡大・縮小','zoom-in','Zoom',{cw:pcKeys(mod,'='),ccw:pcKeys(mod,'-')});n('pc','turn:pctab','タブの切り替え','panels-top-left','Tabs',{cw:pcKeys('ctrl','tab'),ccw:pcKeys('ctrl','shift','tab')});
 k('home','mqtt','家の機器に合図を送る (MQTT)','lightbulb','Light',{type:'mqtt',topic:''},{rotate:true});k('home','http','Web の操作を呼び出す (HTTP)','globe','Web',{type:'http',url:''},{rotate:true});k('home','wol','パソコンの電源を入れる','power','Wake PC',{type:'wol',mac:''});
 n('home','turn:pair','右と左で別の操作をする','arrow-up-down','',{});
 k('page','page:next','次のページへ','arrow-right','Next pg',pageTurn(1),{rotate:true});k('page','page:prev','前のページへ','arrow-left','Prev pg',pageTurn(-1),{rotate:true});k('page','page:go','決めたページへ','folder-open','Page',{type:'page',page:0});
 n('page','turn:page','ページを切り替える','layers','Page',{cw:pageTurn(1),ccw:pageTurn(-1)});
 k('script','script','スクリプトの機能を呼ぶ','terminal','Script',{type:'script',fn:''},{rotate:true});n('script','turn:script','スクリプトに回した向きを渡す','terminal','Script',{cw:{type:'script',fn:'',args:[1]},ccw:{type:'script',fn:'',args:[-1]}});
 return l;}
/* several at once: [column, row, function, other fields] on the keys, functions for the knobs of the nearer side */
const setsOf=mod=>[
 {id:'music',cat:'music',name:'音楽ひとそろい',note:'キー5つとノブ3つ',keys:[[0,0,'op:spotify:now_playing'],[1,0,'op:spotify:prev'],[2,0,'op:spotify:play_pause'],[3,0,'op:spotify:next'],[0,1,'op:spotify:shuffle']],knobs:['dial:spotify:playlist','dial:spotify:song','dial:spotify:volume']},
 {id:'play',cat:'music',name:'再生まわりだけ',note:'キー3つを横に',keys:[[0,0,'op:spotify:prev'],[1,0,'op:spotify:play_pause'],[2,0,'op:spotify:next']],knobs:[]},
 {id:'edit',cat:'pc',name:'編集のショートカット',note:'キー4つを2段に',keys:[['c','Copy','copy'],['v','Paste','clipboard-paste'],['z','Undo','undo-2'],['s','Save','save']].map(([c,label,icon],i)=>[i%2,i>>1,'pc:hotkey',{label,icon:'builtin:'+icon,action:pcKeys(mod,c)}]),knobs:[]}];
/* ---- which function is it? '' = none; an id that is not in fnList(): shown by its own words, never changed by itself ---- */
const canon=x=>JSON.stringify(x,(k,v)=>v&&typeof v==='object'&&!Array.isArray(v)?Object.fromEntries(Object.entries(v).sort((a,b)=>a[0]<b[0]?-1:1)):v);
function fnOfAction(a){if(!a)return '';const t=a.type;if(t==='service')return 'op:'+a.service+':'+a.op;
 if(t==='page')return a.page===undefined&&a.delta===1?'page:next':a.page===undefined&&a.delta===-1?'page:prev':'page:go';
 return t==='pc'?'pc:'+(a.cmd==='media'&&a.action==='mute'?'mute':a.cmd):String(t);}
/* 'dials': several modes, a press changes the mode */
function fnOfTurn(k){if(!k)return '';if(k.dial){const m=k.dial.modes;return Array.isArray(m)&&m.length===1&&m[0]?'dial:'+k.dial.service+':'+m[0].mode:'dials';}
 const {cw,ccw}=k;if(!cw&&!ccw)return '';const both=(t,f)=>cw&&ccw&&cw.type===t&&ccw.type===t&&f();
 if(both('page',()=>canon([cw,ccw])===canon([pageTurn(1),pageTurn(-1)])))return 'turn:page';
 if(both('script',()=>cw.fn===ccw.fn&&canon([cw.args,ccw.args])==='[[1],[-1]]'))return 'turn:script';
 if(both('pc',()=>canon([cw,ccw])===canon([pcMedia('vol_up'),pcMedia('vol_down')])))return 'turn:pcvol';
 return 'turn:pair';}
/* ---- places: {t:'k', i:0..} a key, {t:'n', i:1..6} a knob ---- */
const listOf=(page,t)=>t==='k'?(page.keys=page.keys||[]):(page.knobs=page.knobs||[]);
const getAt=(page,t,i)=>((t==='k'?page.keys:page.knobs)||[]).find(x=>x.index===i);
function putAt(page,t,i,x){const l=listOf(page,t),n=l.findIndex(y=>y.index===i);if(!x){if(n>=0)l.splice(n,1);return;}x={...x,index:i};if(n>=0)l[n]=x;else l.push(x);}
const KNOB_POS={1:'左上',2:'左中',3:'左下',4:'右上',5:'右中',6:'右下'}, posName=(t,i)=>t==='k'?(i>>2)+1+'段目の'+(i%4+1)+'番':KNOB_POS[i]+'のノブ';
const looks=(f,color)=>({...(f.label?{label:f.label}:{}),...(f.label!==''?{icon:'builtin:'+f.icon,icon_color:color}:{}),...(f.toggle?{toggle:true}:{})});
const colorOf=(f,svc)=>catOf(f.cat,svc)[1];
/* May f go to a place? slot of a knob: 'turn' | 'press' | 'cw' | 'ccw', '' = where it fits. The slot it goes to, or {no: why not} */
function slotFor(f,t,slot){if(t==='k')return f.t==='n'?{no:'回す機能は、左右のノブに置いてください'}:f.key?'key':{no:'この機能は、キーには置けません'};
 if(f.t==='n')return slot===''||slot==='turn'?'turn':{no:'ここには、押す機能を置いてください'};
 if(slot==='turn')return {no:'ここには、回す機能を置いてください'};
 if(slot==='cw'||slot==='ccw')return f.rotate?slot:{no:'この機能は、回す操作には向きません'};
 return f.press?'press':{no:'この機能は、ノブを押す操作には置けません'};}
/* Puts f on a place; what was there for the same slot is replaced, with its look. Returns the slot, or {no} */
function placeFn(page,t,i,f,slot,svc,more){const s=slotFor(f,t,slot||'');if(s.no)return s;const had=getAt(page,t,i),color=colorOf(f,svc);
 if(f.id==='turn:pair'&&had&&(had.cw||had.ccw))return s;   /* what the two directions do now is what is changed next */
 if(t==='k'){putAt(page,t,i,{...looks(f,color),action:f.action(),...(more||{})});return s;}
 const x=had?clone(had):{},toned=()=>{const o=looks(f,color);delete o.toggle;return o;};
 if(s==='turn'){for(const k of ['dial','cw','ccw','repeat','bar','label','label_color','label_size','label_pos','icon','icon_color'])delete x[k];Object.assign(x,f.turn());if(!x.dial)Object.assign(x,toned());}
 else{x[s]=f.action();if(!x.dial&&!x.label&&!x.icon)Object.assign(x,toned());}
 putAt(page,t,i,x);return s;}
/* Takes the function of one slot away; a place without any function is empty. */
function clearSlot(page,t,i,slot){const x=getAt(page,t,i);if(!x)return;if(t==='n'&&slot){const y={...x};for(const k of slot==='turn'?['dial','cw','ccw','repeat']:[slot])delete y[k];if(y.dial||y.cw||y.ccw||y.press)return putAt(page,t,i,y);}putAt(page,t,i);}
/* what is on a moves to b (a page and a place each), what was on b goes back to a */
function swap(a,b){const x=getAt(a.page,a.t,a.i),y=getAt(b.page,b.t,b.i);putAt(b.page,b.t,b.i,x);putAt(a.page,a.t,a.i,y);return !!y;}
/* the keys of a set when it is dropped on key i: moved in from the edge until it fits */
function setKeys(s,i){const w=Math.max(...s.keys.map(k=>k[0])),h=Math.max(...s.keys.map(k=>k[1])),x=Math.min(i%4,3-w),y=Math.min(i>>2,2-h);return s.keys.map(k=>(y+k[1])*4+x+k[0]);}
const setKnobs=(s,i)=>s.knobs.map((_,n)=>(i%4<2?1:4)+n);
/* returns how many places had something else */
function placeSet(page,i,s,fns,svc){const find=id=>fns.find(f=>f.id===id),ks=setKeys(s,i),ns=setKnobs(s,i);let over=0;
 s.keys.forEach((k,n)=>{const f=find(k[2]);if(!f)return;if(getAt(page,'k',ks[n]))over++;placeFn(page,'k',ks[n],f,'',svc,k[3]);});
 s.knobs.forEach((id,n)=>{const f=find(id);if(!f)return;if(getAt(page,'n',ns[n])){over++;putAt(page,'n',ns[n]);}placeFn(page,'n',ns[n],f,'turn',svc);});return over;}
/* ---- everything of one service together (REQ-0045) ---- */
const usesSvc=(x,id)=>!!x&&[x.action,x.dial,x.cw,x.ccw,x.press].some(a=>a&&a.service===id);
const svcPlaces=(page,t,id)=>((t==='k'?page.keys:page.knobs)||[]).filter(x=>usesSvc(x,id)&&(t==='n'?x.index>0:x.index<12)).map(x=>x.index);
/* [from, to] for each of them when the one on `from` is taken to `to`; the arrangement stays, and nothing leaves the edge */
function groupTo(page,t,id,from,to){const src=svcPlaces(page,t,id),clamp=(d,l,max)=>Math.max(-Math.min(...l),Math.min(max-Math.max(...l),d));
 if(t==='n'){const d=clamp(to-from,src.map(i=>i-1),5);return src.map(i=>[i,i+d]);}
 const dx=clamp(to%4-from%4,src.map(i=>i%4),3),dy=clamp((to>>2)-(from>>2),src.map(i=>i>>2),2);return src.map(i=>[i,i+dx+dy*4]);}
/* moves them; what was in the way goes to the place that the mover left, or to another one that is free now */
function moveGroup(a,b,t,moves){const things=moves.map(m=>getAt(a,t,m[0])),src=moves.map(m=>m[0]),dst=moves.map(m=>m[1]),same=a===b;
 const out=moves.filter(m=>getAt(b,t,m[1])&&!(same&&src.includes(m[1]))).map(m=>[m[0],getAt(b,t,m[1])]),free=same?src.filter(i=>!dst.includes(i)):[...src];
 src.forEach(i=>putAt(a,t,i));dst.forEach((i,n)=>putAt(b,t,i,things[n]));const rest=out.filter(([i,x])=>{const n=free.indexOf(i);if(n<0)return true;free.splice(n,1);putAt(a,t,i,x);return false;});rest.forEach(([,x],n)=>putAt(a,t,free[n],x));}
/* ---- what is not saved yet, and what the device would refuse (REQ-0071) ---- */
/* [old page or null, index in cur or -1] in order: which page is which, also after one was added, taken away or renamed. Of all ways to pair them
 * in order the one with the most in common: the name, then what is on them */
function pairPages(old,cur){const a=old.pages,b=cur.pages,W=a.map(()=>[]),L=[...a,0].map(()=>Array(b.length+1).fill(0)),r=[];
 const all=p=>new Set(['k','n'].flatMap(t=>((t==='k'?p.keys:p.knobs)||[]).map(x=>t+canon(x)))),A=a.map(all),B=b.map(all);   /* once for each page: this runs with every letter that is typed */
 const common=(x,y)=>{let c=a[x].name===b[y].name?100:1;for(const k of A[x])if(B[y].has(k))c+=2;return c;};
 for(let x=a.length-1;x>=0;x--)for(let y=b.length-1;y>=0;y--){W[x][y]=common(x,y);L[x][y]=Math.max(L[x+1][y],L[x][y+1],L[x+1][y+1]+W[x][y]);}
 for(let x=0,y=0;x<a.length||y<b.length;)if(x<a.length&&y<b.length&&L[x][y]===L[x+1][y+1]+W[x][y])r.push([a[x++],y++]);else if(x<a.length&&L[x][y]===L[x+1][y])r.push([a[x++],-1]);else r.push([null,y++]);
 return r;}
/* one line for each difference between two settings. say(entry, t): what is on a place, in words */
function changes(old,cur,say){const r=[],same=(a,b)=>canon(a)===canon(b);
 for(const [a,n] of pairPages(old,cur)){const b=cur.pages[n];if(!b){r.push('ページ「'+a.name+'」を消した');continue;}if(!a){r.push('ページ「'+b.name+'」を足した');continue;}
  if(a.name!==b.name)r.push('ページの名前: '+a.name+' から '+b.name);if(a.button_color!==b.button_color)r.push(b.name+': 丸ボタンの色');
  for(const t of ['k','n'])for(const i of new Set([...(t==='k'?a.keys:a.knobs)||[],...(t==='k'?b.keys:b.knobs)||[]].map(x=>x.index).sort((x,y)=>x-y))){const x=getAt(a,t,i),y=getAt(b,t,i);if(same(x,y))continue;
   const u=say(x,t),v=say(y,t);r.push(b.name+' '+posName(t,i)+': '+(u===v?v+' の設定':u+' から '+v));}}
 for(const [k,name] of [['brightness','画面の明るさ'],['haptic','振動'],['mqtt','家の機器のつなぎ先'],['history','設定の履歴を残す数']])if(!same(old[k],cur[k]))r.push(name);
 return r;}
/* The first thing in the changed places that the device would refuse: {p, t, i, slot, msg}, or null. t '' is the name of
 * the page. What is as it was saved is left alone. check(action), checkDial(dial): [{msg}]. */
const NAME_MAX=31,LABEL_MAX=47,bytesOf=v=>new TextEncoder().encode(v||'').length;   /* config_validate.c */
function firstProblem(old,cur,check,checkDial){const was=[];for(const [a,n] of pairPages(old,cur))if(n>=0)was[n]=a;
 for(let p=0;p<cur.pages.length;p++){const page=cur.pages[p],o=was[p];
  if((!o||o.name!==page.name)&&bytesOf(page.name)>NAME_MAX)return {p,t:'',i:0,slot:'',msg:'ページの名前が長すぎます ('+NAME_MAX+' バイトまで。日本語は 1 文字が 3 バイト)'};
  for(const t of ['k','n'])for(const x of (t==='k'?page.keys:page.knobs)||[]){if(o&&canon(getAt(o,t,x.index))===canon(x))continue;const at={p,t,i:x.index};
   for(const [slot,a,f] of t==='k'?[['key',x.action,check]]:[['turn',x.dial,checkDial],['cw',x.cw,check],['ccw',x.ccw,check],['press',x.press,check]]){const e=a?f(a):[];if(e.length)return {...at,slot,msg:e.map(z=>z.msg).join(' / ')};}
   if(bytesOf(x.label)>LABEL_MAX)return {...at,slot:'',msg:'本体に出す文字が長すぎます ('+LABEL_MAX+' バイトまで。日本語は 1 文字が 3 バイト)'};}}
 return null;}
/* ---- links to Spotify (REQ-0072) ---- */
/* a share link or a URI of a playlist or an album, as people paste it -> {uri, url, kind}; null: it is something else. (spotify_normalize_uri) */
function spotifyList(text){const t=text.trim(),m=/^(?:https?:\/\/)?open\.spotify\.com\/(?:intl-[^/?#]+\/)?(?:embed\/)?(?:user\/[^/?#]+\/)?(playlist|album)\/([A-Za-z0-9]{22})\/?(?:[?#].*)?$/i.exec(t)||/^spotify:(?:user:[^:]+:)?(playlist|album):([A-Za-z0-9]{22})$/i.exec(t);
 if(!m)return null;const kind=m[1].toLowerCase();return {uri:'spotify:'+kind+':'+m[2],url:'https://open.spotify.com/'+kind+'/'+m[2],kind:kind==='album'?'アルバム':'プレイリスト'};}
/* what is pasted (one or more links) added to a list: {list, err}; nothing is added when something in it is wrong */
function addLinks(list,text,max){const l=[...list];for(const w of text.split(/\s+/).filter(x=>x)){const x=spotifyList(w);
  if(!x)return {list,err:'プレイリストかアルバムの共有リンクではないようです: '+w.slice(0,60)};
  if(l.some(y=>(spotifyList(y)||{}).uri===x.uri))return {list,err:'もう入っています'};if(l.length>=max)return {list,err:max+' 個までです'};l.push(x.uri);}
 return {list:l,err:l.length===list.length?'共有リンクを貼ってください':''};}
/* every knob that lets choose playlists: [{p, i, mode: its entry in the dial}] */
const playlistKnobs=cfg=>cfg.pages.flatMap((p,n)=>(p.knobs||[]).flatMap(k=>k.dial&&k.dial.service==='spotify'&&Array.isArray(k.dial.modes)?k.dial.modes.filter(m=>m&&m.mode==='playlist').map(mode=>({p:n,i:k.index,mode})):[]));
