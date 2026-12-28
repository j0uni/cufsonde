// Field navigation geometry, local only.
// Sonde objects are those of docs/API.md: lat/lon/alt are the last valid position (null when
// none), `age` seconds since the last frame, `posAge` seconds since that position.
export const rad=Math.PI/180;
export const validPoint=p=>!!p&&Number.isFinite(p.lat)&&Number.isFinite(p.lon)&&Math.abs(p.lat)<=90&&Math.abs(p.lon)<=180;
export function distance(a,b){if(!validPoint(a)||!validPoint(b))return null;const dy=(b.lat-a.lat)*rad,dx=(b.lon-a.lon)*rad,x=Math.sin(dy/2)**2+Math.cos(a.lat*rad)*Math.cos(b.lat*rad)*Math.sin(dx/2)**2;const h=Math.min(1,Math.max(0,x));return 6371000*2*Math.atan2(Math.sqrt(h),Math.sqrt(1-h));}
export function bearing(a,b){if(!validPoint(a)||!validPoint(b)||distance(a,b)<0.01)return null;const d=(b.lon-a.lon)*rad,y=Math.sin(d)*Math.cos(b.lat*rad),x=Math.cos(a.lat*rad)*Math.sin(b.lat*rad)-Math.sin(a.lat*rad)*Math.cos(b.lat*rad)*Math.cos(d);return (Math.atan2(y,x)/rad+360)%360;}
export function compass(b){if(!Number.isFinite(b))return '—';return ['N','NNE','NE','ENE','E','ESE','SE','SSE','S','SSW','SW','WSW','W','WNW','NW','NNW'][Math.round(b/22.5)%16];}
/** Degrees above the horizon, over a curved earth with normal refraction (4/3 radius); null when unknown. */
export function elevation(a,altA,b){const d=distance(a,b);if(d===null||d<1||!Number.isFinite(altA)||!Number.isFinite(b.alt))return null;return Math.atan2(b.alt-altA-d*d/(2*6371000*4/3),d)/rad;}
/** True when the newest frames still carried the position (it is not older than the signal). */
export const positionFresh=s=>validPoint(s)&&Number.isFinite(s.posAge)&&Number.isFinite(s.age)&&s.posAge-s.age<=5;
export function phase(s,age){if(!s)return 'Nothing heard yet';if(!Number.isFinite(age)||age>30)return 'Signal lost';if(!positionFresh(s))return 'No current position';if(!Number.isFinite(s.vs))return 'Vertical speed unknown';return s.vs<-.5?'Descending':s.vs>.5?'Ascending':'Nearly stationary';}
export function addTrail(trail,point){if(!validPoint(point))return trail;const last=trail.at(-1);if(last&&distance(last,point)<2)return trail;return [...trail.slice(-179),{lat:point.lat,lon:point.lon}];}
/** Where one has moved during the last minute: points with their time `t` (ms), oldest first. */
export function minuteTrail(trail,point,now=Date.now()){const kept=trail.filter(q=>now-q.t<=60000);if(!validPoint(point))return kept;const last=kept.at(-1);if(last&&distance(last,point)<2)return kept;return [...kept,{lat:point.lat,lon:point.lon,t:now}];}
export const coords=p=>validPoint(p)?`${p.lat.toFixed(5)}, ${p.lon.toFixed(5)}`:'';
export async function copyCoords(button,point){const label=button.dataset.label||(button.dataset.label=button.textContent);const say=t=>{button.textContent=t;clearTimeout(button._t);button._t=setTimeout(()=>{button.textContent=label;},2500);};const text=coords(point);if(!text)return false;try{if(navigator.clipboard&&isSecureContext)await navigator.clipboard.writeText(text);else{const t=document.createElement('textarea');t.value=text;t.style.position='fixed';t.style.opacity='0';document.body.append(t);t.select();const ok=document.execCommand('copy');t.remove();if(!ok)throw Error('copy');}say('Copied');return true;}catch{say('Copy failed');return false;}}
