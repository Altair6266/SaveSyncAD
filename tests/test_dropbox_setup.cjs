// Offline checks of the real inline script. No browser, network or real credentials.
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const assert = require('node:assert/strict');
const { webcrypto, createHash } = require('node:crypto');
const html = fs.readFileSync(path.join(__dirname, '../tools/dropbox_setup.html'), 'utf8');
const inline = html.match(/<script>([\s\S]*?)<\/script>/)[1];
new vm.Script(inline);
function element(attrs = {}) {
  return { attrs, value: '', textContent: '', style: {}, disabled: false,
    getAttribute(k) { return this.attrs[k]; }, setAttribute(k,v) { this.attrs[k]=v; }, select() {} };
}
function fixture(fallback = false) {
  const nodes = Object.fromEntries([...html.matchAll(/\bid="([^"]+)"/g)].map(m => [m[1], element()]));
  nodes.go.disabled=true; nodes.out.style.display='none';
  const labels = [...html.matchAll(/data-i18n="([^"]+)"/g)].map(m => element({'data-i18n':m[1]}));
  const buttons = ['en','ru','ua','jp'].map(code => element({'data-lang':code}));
  const languageGroup=element(), saved=new Map(), calls=[], urls=[], downloads=[];
  const state={block:false,mode:'success',copy:true,blob:null,revoked:false};
  const doc={documentElement:{lang:'en'},title:'',
    getElementById(id) { assert.ok(nodes[id],`Missing DOM element: ${id}`);return nodes[id]; },
    querySelectorAll(selector) { return selector==='[data-i18n]'?labels:buttons; },
    querySelector(selector) { assert.equal(selector,'.languages');return languageGroup; },
    body:{appendChild(){},removeChild(){}},
    createElement(tag) { assert.equal(tag,'a');return {click(){downloads.push(this.download);}}; },
    execCommand(command){assert.equal(command,'copy');return state.copy;}
  };
  const crypto={getRandomValues:array=>webcrypto.getRandomValues(array),subtle:fallback?null:webcrypto.subtle};
  const context={document:doc,crypto,TextEncoder,Uint8Array,Blob,
    window:{crypto,open(url){assert.equal(url,'about:blank');return state.block?null:{opener:{},location:{replace(u){urls.push(u);}},close(){}};}},
    sessionStorage:{setItem(k,v){saved.set(k,v);},getItem(k){return saved.get(k)||null;}},
    btoa:s=>Buffer.from(s,'binary').toString('base64'),
    URL:{createObjectURL(blob){state.blob=blob;return 'blob:offline-check';},revokeObjectURL(){state.revoked=true;}},
    setTimeout(fn){fn();},
    async fetch(url,options){
      assert.match(url,/^https:\/\/api\.dropboxapi\.com\//);calls.push({url,options});
      if(state.mode==='network')throw Error('offline');
      if(url.endsWith('/oauth2/token'))return {ok:state.mode!=='server',text:async()=>JSON.stringify(state.mode==='server'?{error:'invalid_grant'}:{refresh_token:'TEST_REFRESH_NOT_REAL',access_token:'TEST_ACCESS_NOT_REAL',scope:'files.content.read'})};
      assert.ok(url.endsWith('/users/get_current_account'));
      return {json:async()=>{if(state.mode==='account')throw Error('account check unavailable');return {name:{display_name:'Offline Test'},email:'test@example.invalid'};}};
    }
  };
  vm.createContext(context);
  vm.runInContext(inline.replace(/\}\)\(\);\s*$/, 'globalThis.__translations=STRINGS;\n})();'),context);
  return {nodes,labels,buttons,doc,saved,calls,urls,downloads,state,context,
    lang(code){buttons.find(b=>b.attrs['data-lang']===code).onclick();}};
}
async function openAndCheck(f) {
  await f.nodes.open.onclick();assert.equal(f.urls.length,1);
  const url=new URL(f.urls[0]);assert.equal(url.origin,'https://www.dropbox.com');
  assert.equal(url.searchParams.get('client_id'),'utg52ylj48j3176');
  assert.equal(url.searchParams.get('code_challenge_method'),'S256');
  const verifier=f.saved.get('ssad_verifier');assert.equal(verifier.length,64);
  assert.equal(url.searchParams.get('code_challenge'),createHash('sha256').update(verifier).digest('base64url'));
  assert.equal(f.nodes.go.disabled,false);
}
(async()=>{
  const f=fixture();assert.equal(f.doc.documentElement.lang,'en');assert.match(f.doc.title,/sign-in/);
  assert.equal(f.buttons.length,4);assert.ok(!f.nodes.key);
  f.nodes.code.value='preserved code';f.nodes.ini.value='preserved file';
  for(const [code,tag] of [['en','en'],['ru','ru'],['ua','uk'],['jp','ja']]){
    f.lang(code);assert.equal(f.doc.documentElement.lang,tag);
    assert.equal(f.nodes.code.value,'preserved code');assert.equal(f.nodes.ini.value,'preserved file');
    assert.equal(f.buttons.filter(b=>b.attrs['aria-pressed']==='true').length,1);
    assert.ok(f.labels.every(e=>e.textContent.length));
  }
  for(const [key,translations] of Object.entries(f.context.__translations)){
    assert.equal(translations.length,4,key);
    const slots=s=>(s.match(/\{\w+\}/g)||[]).sort().join(',');
    for(const s of translations){assert.ok(typeof s==='string'&&s.length,key);assert.equal(slots(s),slots(translations[0]),key);}
  }
  f.lang('en');f.nodes.code.value='';f.nodes.go.onclick();assert.match(f.nodes.m2.textContent,/step 1/);
  f.state.block=true;f.nodes.open.onclick();assert.match(f.nodes.m1.textContent,/pop-ups/);
  f.state.block=false;await openAndCheck(f);
  f.nodes.go.onclick();assert.match(f.nodes.m2.textContent,/Paste/);assert.equal(f.calls.length,0);
  f.nodes.code.value='TEST_CODE';const pending=f.nodes.go.onclick();f.nodes.go.onclick();
  f.lang('jp');await pending;assert.equal(f.calls.length,2);assert.equal(f.nodes.open.disabled,false);
  assert.match(f.nodes.ini.value,/app_key=utg52ylj48j3176\nrefresh_token=TEST_REFRESH_NOT_REAL\n/);
  assert.equal(f.nodes.out.style.display,'block');assert.match(f.nodes.m3.textContent,/接続先/);
  const request=new URLSearchParams(f.calls[0].options.body);
  assert.equal(request.get('client_id'),'utg52ylj48j3176');assert.equal(request.get('code_verifier'),f.saved.get('ssad_verifier'));
  const ini=f.nodes.ini.value;f.lang('ua');assert.equal(f.nodes.ini.value,ini);assert.match(f.nodes.m3.textContent,/Підключено/);
  f.nodes.dl.onclick();assert.equal(await f.state.blob.text(),ini);assert.equal(f.downloads[0],'dropbox.ini');assert.equal(f.state.revoked,true);
  f.state.copy=false;f.nodes.cp.onclick();assert.match(f.nodes.m3.textContent,/вручну/);
  f.state.copy=true;f.nodes.cp.onclick();assert.match(f.nodes.m3.textContent,/Скопійовано/);
  for(const mode of ['server','network','account']){
    const other=fixture();await openAndCheck(other);other.state.mode=mode;other.nodes.code.value='TEST_CODE';await other.nodes.go.onclick();
    assert.equal(other.nodes.open.disabled,false);assert.equal(other.nodes.go.disabled,false);
    if(mode==='account'){assert.equal(other.nodes.out.style.display,'block');assert.match(other.nodes.m3.textContent,/account check/i);}
    else {assert.equal(other.nodes.out.style.display,'none');assert.match(other.nodes.m2.className,/err/);}
    other.lang('ru');assert.ok(/[А-Яа-я]/.test((mode==='account'?other.nodes.m3:other.nodes.m2).textContent));
  }
  await openAndCheck(fixture(true));
  console.log('Dropbox setup: 4 languages, state preservation, PKCE (WebCrypto + fallback), INI, download/copy and failures: PASSED. No network requests made.');
})().catch(e=>{console.error(e);process.exitCode=1;});
