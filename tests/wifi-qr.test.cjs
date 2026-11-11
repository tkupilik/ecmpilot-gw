// Exercise the actual locally served encoder and AP QR UI, without real credentials.
const {test}=require('node:test');
const assert=require('node:assert/strict');
const fs=require('node:fs');
const path=require('node:path');
const vm=require('node:vm');
const root=path.join(__dirname,'..');
const html=fs.readFileSync(path.join(root,'main/web/index.html'),'utf8');
const script=[...html.matchAll(/<script>([\s\S]*?)<\/script>/g)].map(x=>x[1]).find(x=>x.includes('/* Wi-Fi AP QR */'));
function page(){
  const ids=Object.fromEntries(['ap-qr','ap-qr-status','ap-password'].map(id=>[id,{value:'',textContent:'',innerHTML:'',hidden:true}]));
  const context=vm.createContext({document:{getElementById:id=>ids[id]}});
  vm.runInContext(fs.readFileSync(path.join(root,'main/web/qrcodegen.js'),'utf8'),context);
  vm.runInContext(script,context);
  const load=(password='APpassword123',enabled=true)=>{
    ids['ap-password'].value=password;
    context.setApQrSettings({ap_ssid:'eCMPilot-TEST',ap_password:password,ap_enabled:enabled});
  };
  return{context,ids,load};
}
test('standard WPA payload escapes Wi-Fi delimiters and quotes',()=>{
  const p=page();
  assert.equal(p.context.wifiQrPayload('eCMPilot-TEST','APpassword123'),'WIFI:T:WPA;S:eCMPilot-TEST;P:APpassword123;;');
  assert.equal(p.context.wifiQrPayload('A;B,C:D\\E"F','p;ass,word:"\\'),String.raw`WIFI:T:WPA;S:A\;B\,C\:D\\E\"F;P:p\;ass\,word\:\"\\;;`);
});
test('QR is black on white with a four-module quiet zone and no plaintext credentials',()=>{
  const p=page();p.load();const svg=p.ids['ap-qr'].innerHTML;
  assert.equal(p.ids['ap-qr'].hidden,false);
  assert.match(svg,/fill="#fff"/);assert.match(svg,/fill="#000"/);
  assert.ok(!svg.includes('APpassword123'));
  const size=Number(svg.match(/viewBox="0 0 (\d+) (\d+)"/)[1]);
  for(const match of svg.matchAll(/M(\d+),(\d+)h1v1h-1z/g)){
    const x=Number(match[1]),y=Number(match[2]);
    assert.ok(x>=4&&y>=4&&x<size-4&&y<size-4);
  }
});
test('unsaved password hides old code; failed save cannot publish edited credentials',()=>{
  const p=page();p.load();const original=p.ids['ap-qr'].innerHTML;
  p.ids['ap-password'].value='new saved password';p.context.renderApQr();
  assert.equal(p.ids['ap-qr'].hidden,true);assert.equal(p.ids['ap-qr'].innerHTML,'');
  assert.match(p.ids['ap-qr-status'].textContent,/Save/);
  p.ids['ap-password'].value='';p.context.renderApQr();
  assert.equal(p.ids['ap-qr'].innerHTML,original);
  p.load('new saved password');assert.notEqual(p.ids['ap-qr'].innerHTML,original);
});
test('disabled AP has accurate guidance without changing the AP policy',()=>{
  const p=page();p.load('APpassword123',false);
  assert.equal(p.ids['ap-qr'].hidden,false);
  assert.match(p.ids['ap-qr-status'].textContent,/Enable AP fallback/);
});
test('missing settings and missing encoder hide the image without breaking Wi-Fi setup',()=>{
  const p=page();p.context.setApQrSettings({ap_ssid:'',ap_password:''});
  assert.equal(p.ids['ap-qr'].hidden,true);
  vm.runInContext('qrcodegen=undefined',p.context);p.load();
  assert.equal(p.ids['ap-qr'].hidden,true);assert.match(p.ids['ap-qr-status'].textContent,/could not be generated/);
});
test('maximum printable password, whitespace and HTML-like text encode safely',()=>{
  for(const password of [';'.repeat(63),' leading and trailing ','<script>"\\;,: password']){
    const p=page();p.load(password);assert.equal(p.ids['ap-qr'].hidden,false);
    assert.ok(!p.ids['ap-qr'].innerHTML.includes('<script>'));
  }
});
test('encoder is served locally and refresh hooks use saved values after successful save',()=>{
  assert.match(html,/<script src="\/qrcodegen\.js"><\/script>/);
  assert.match(html,/byId\('ap-password'\)\.oninput=renderApQr/);
  const save=html.slice(html.indexOf("byId('save').onclick"),html.indexOf("byId('upload').onclick"));
  assert.ok(save.indexOf('await api(')<save.indexOf('setApQrSettings('));
  assert.ok(save.indexOf('setApQrSettings(')<save.indexOf('if(result.restarting)'));
});
