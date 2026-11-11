const {test}=require('node:test');
const assert=require('node:assert/strict');
const fs=require('node:fs'),vm=require('node:vm'),path=require('node:path');
const script=[...fs.readFileSync(path.join(__dirname,'../main/web/index.html'),'utf8').matchAll(/<script>([\s\S]*?)<\/script>/g)].map(x=>x[1]).find(x=>x.includes('/* Off-peak charging settings */'));
class Element{
  constructor(tag='div'){this.tag=tag;this.children=[];this.hidden=false;this.checked=false;this.disabled=false;this.value='';this.textContent='';}
  append(...items){this.children.push(...items);}replaceChildren(...items){this.children=items;}
  setAttribute(key,value){this[key]=value;}
  querySelectorAll(tag){return this.children.flatMap(x=>[...(x.tag===tag?[x]:[]),...(x.querySelectorAll?.(tag)||[])]);}
}
async function page(){
  const ids=Object.fromEntries(['clock','enabled','editor','slots','add','status','save','reload','message'].map(x=>['charge-plan-'+x,new Element()]));ids['panel-home']=new Element();
  let snapshot={rev:1,enabled:false,blocked_intervals:[],state:'disabled',active:false,next_local:null,clock:{local:'2026-11-11T07:00'}},failure=null,interval;
  const requests=[],flush=()=>new Promise(r=>setImmediate(r));
  const fetch=async(url,options)=>{
    assert.equal(url,'/api/charge-schedule');requests.push({url,options});
    if(options){if(failure)return{ok:false,status:409,text:async()=>failure};snapshot={...snapshot,...JSON.parse(options.body),rev:snapshot.rev+1};}
    return{ok:true,json:async()=>JSON.parse(JSON.stringify(snapshot))};
  };
  vm.runInNewContext(script,{document:{getElementById:x=>ids[x],createElement:t=>new Element(t),createTextNode:text=>({textContent:text})},fetch,onTabChange:()=>{},setInterval:fn=>{interval=fn;}});
  await flush();
  return{ids,e:x=>ids['charge-plan-'+x],requests,flush,poll:async()=>{interval();await flush();},snapshot:x=>{snapshot={...snapshot,...x};},fail:x=>{failure=x;}};
}
test('disabled schedule collapses periods; explicit save carries vehicle-clock times and weekdays',async()=>{
  const p=await page(),e=p.e;assert.equal(e('editor').hidden,true);assert.match(e('clock').textContent,/07:00/);
  e('enabled').checked=true;e('enabled').onchange();assert.equal(e('editor').hidden,false);
  const inputs=e('slots').querySelectorAll('input');assert.equal(inputs[1].value,'07:00');inputs[1].value='23:00';inputs[1].oninput();
  await e('save').onclick();const sent=JSON.parse(p.requests.at(-1).options.body);
  assert.deepEqual(sent,{rev:1,enabled:true,blocked_intervals:[{enabled:true,days:127,from:'23:00',to:'09:00'}]});
  assert.match(e('message').textContent,/Saved/);
});
test('polling preserves drafts and revision but updates vehicle time and status',async()=>{
  const p=await page(),e=p.e;e('enabled').checked=true;e('enabled').onchange();
  const from=e('slots').querySelectorAll('input')[1];from.value='08:00';from.oninput();
  p.snapshot({rev:2,state:'blocked',active:true,next_local:'2026-11-11T09:00',clock:{local:'2026-11-11T08:15'}});await p.poll();
  assert.equal(e('slots').querySelectorAll('input')[1].value,'08:00');assert.match(e('clock').textContent,/08:15/);
  p.fail('settings_conflict');await e('save').onclick();assert.equal(JSON.parse(p.requests.at(-1).options.body).rev,1);assert.match(e('message').textContent,/changed elsewhere/);
});
test('invalid periods cannot save; maximum is eight and save freezes all inputs',async()=>{
  const p=await page(),e=p.e;e('enabled').checked=true;e('enabled').onchange();
  const from=e('slots').querySelectorAll('input')[1];from.value='09:00';from.oninput();
  await e('save').onclick();assert.ok(p.requests.every(x=>!x.options));
  from.value='07:00';from.oninput();for(let i=0;i<10;i++)e('add').onclick();assert.equal(e('slots').children.length,8);assert.equal(e('add').disabled,true);
  const saving=e('save').onclick();assert.ok(e('slots').querySelectorAll('input').every(input=>input.disabled));await saving;
  assert.equal(e('enabled').disabled,false);
});
test('hidden home stops polling and passive reads never send settings',async()=>{
  const p=await page();await p.poll();assert.ok(p.requests.every(x=>!x.options));const count=p.requests.length;
  p.ids['panel-home'].hidden=true;await p.poll();assert.equal(count,p.requests.length);
});
