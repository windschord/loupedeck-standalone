/* Dragging with a pointer (mouse, pen, finger): a function of the list, or what is on a key or a knob, to another place (REQ-0070).
 * Not the drag and drop of HTML: a finger cannot start that one, and Safari draws its picture differently.
 *
 *   ldDrag(root, {
 *     source(el)      what a press on el would drag: {item, el} or null
 *     start(item)     the drag begins; returns the element that follows the pointer
 *     over(item, el)  el is under the pointer now (null: none)
 *     drop(item, el)  released on el; not called when the drag is given up
 *     tap(item)       a finger rested for long, but did not move: it meant a tap
 *     end()           always last
 *   })
 *
 * A mouse has to move DRAG_PX before it is a drag, so a click stays a click. A finger has to rest for DRAG_HOLD_MS first: until then a
 * movement scrolls the page. Escape gives up. */
const DRAG_PX=6,DRAG_HOLD_MS=280;
function ldDrag(root,o){
 let d=null,swallow=null;
 const still=e=>{if(e.cancelable)e.preventDefault();};   /* a finger that drags must not scroll the page */
 const at=(x,y)=>document.elementFromPoint(x,y);
 const place=()=>{d.ghost.style.left=d.x+'px';d.ghost.style.top=d.y+'px';o.over(d.item,at(d.x,d.y));};
 function begin(){d.on=true;d.el.addEventListener('touchmove',still,{passive:false});
  d.ghost=o.start(d.item);d.ghost.style.position='fixed';d.ghost.style.pointerEvents='none';document.body.append(d.ghost);place();}
 function finish(drop){const w=d;d=null;clearTimeout(w.timer);if(!w.on)return;
  w.el.removeEventListener('touchmove',still);w.ghost.remove();swallow={x:w.x,y:w.y};const s=swallow;setTimeout(()=>{if(swallow===s)swallow=null;},w.touch?400:0);   /* the click that a browser sends after the drag; after a finger it can be late */
  if(drop&&w.far)o.drop(w.item,at(w.x,w.y));else if(drop)o.tap(w.item);o.end();}
 root.addEventListener('pointerdown',e=>{if(d||e.button||!e.isPrimary)return;const s=o.source(e.target);if(!s)return;
  d={item:s.item,el:s.el,id:e.pointerId,x:e.clientX,y:e.clientY,x0:e.clientX,y0:e.clientY,on:false,touch:e.pointerType==='touch'};
  if(d.touch)d.timer=setTimeout(begin,DRAG_HOLD_MS);});
 document.addEventListener('pointermove',e=>{if(!d||e.pointerId!==d.id)return;d.x=e.clientX;d.y=e.clientY;if(Math.hypot(d.x-d.x0,d.y-d.y0)>=DRAG_PX)d.far=true;
  if(!d.on){if(!d.far)return;if(d.touch){clearTimeout(d.timer);d=null;return;}begin();return;}
  place();});
 document.addEventListener('pointerup',e=>{if(!d||e.pointerId!==d.id)return;d.x=e.clientX;d.y=e.clientY;finish(true);});
 document.addEventListener('pointercancel',e=>{if(d&&e.pointerId===d.id)finish(false);});
 document.addEventListener('keydown',e=>{if(d&&d.on&&e.key==='Escape'){e.preventDefault();e.stopPropagation();finish(false);}},true);
 document.addEventListener('dragstart',e=>{if(d)e.preventDefault();});   /* a picture or a link inside would start the browser's own drag */
 document.addEventListener('selectstart',e=>{if(d&&d.on)e.preventDefault();});
 root.addEventListener('contextmenu',e=>{if(d&&d.touch)e.preventDefault();});   /* a long press */
 document.addEventListener('click',e=>{const s=swallow;swallow=null;if(s&&Math.hypot(e.clientX-s.x,e.clientY-s.y)<30){e.preventDefault();e.stopPropagation();}},true);
}
