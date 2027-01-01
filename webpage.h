// The page served in "Add books" mode.
#pragma once
static const char PAGE[] = R"HTML(<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Pocket reader</title>
<style>
body{font:17px/1.5 system-ui,sans-serif;max-width:34em;margin:0 auto;padding:1em;color:#222;background:#faf9f6}
h1{font-size:1.4em}h2{font-size:1.1em;margin-top:2em}
li{display:flex;gap:1em;align-items:center;padding:.4em 0;border-bottom:1px solid #ddd}
ul{list-style:none;padding:0}li span{flex:1;overflow-wrap:anywhere}small{color:#666}
button,input{font:inherit;padding:.4em .7em;max-width:100%;box-sizing:border-box}
label{display:block;margin:.6em 0}#msg{min-height:1.5em;font-weight:600}
</style>
<h1>Pocket reader</h1>
<label>Add books (.txt)<br><input type="file" id="files" accept=".txt,text/plain" multiple></label>
<div id="msg" role="status"></div>
<ul id="list"></ul><small id="free"></small>
<h2>Home Wi-Fi</h2>
<p><small>Optional. The reader will join this network next time instead of making its own. Leave the name empty to forget it.</small></p>
<form id="wifi"><label>Network name<br><input name="ssid" maxlength="32" autocapitalize="none"></label>
<label>Password<br><input name="pass" type="password" maxlength="63"></label><button>Save</button></form>
<script>
const $=id=>document.getElementById(id),msg=t=>$('msg').textContent=t,H={'X-Reader':'1'};
const kb=n=>n<1e6?Math.ceil(n/1e3)+' KB':(n/1e6).toFixed(1)+' MB';
let free=0;
async function load(){
  const d=await (await fetch('/list')).json();free=d.free;$('list').textContent='';
  for(const b of d.books){
    const li=document.createElement('li'),s=document.createElement('span'),k=document.createElement('small'),x=document.createElement('button');
    s.textContent=b.n;k.textContent=kb(b.s);x.textContent='Delete';
    x.onclick=async()=>{if(!confirm('Delete '+b.n+'?'))return;
      const r=await fetch('/delete',{method:'POST',headers:H,body:new URLSearchParams({name:b.n})});msg(await r.text());load()};
    li.append(s,k,x);$('list').append(li)}
  $('free').textContent=kb(free)+' free';
}
const send=f=>new Promise(done=>{
  const x=new XMLHttpRequest(),d=new FormData();d.append('file',f,f.name);
  x.upload.onprogress=e=>msg('Sending '+f.name+': '+Math.round(100*e.loaded/e.total)+'%');
  x.onload=()=>done(x.status==200?'':x.responseText);x.onerror=()=>done('Connection lost.');
  x.open('POST','/upload');x.setRequestHeader('X-Reader','1');x.send(d)});
$('files').onchange=async e=>{
  let ok=0,bad=[];
  for(const f of [...e.target.files]){
    const err=!/\.txt$/i.test(f.name)?'Only .txt files work.':f.size>free?'Not enough space.':await send(f);
    if(err)bad.push(f.name+': '+err);else ok++;
    await load().catch(()=>{})}
  e.target.value='';msg((ok?ok+' added. ':'')+bad.join(' '))};
$('wifi').onsubmit=async e=>{e.preventDefault();
  const r=await fetch('/wifi',{method:'POST',headers:H,body:new URLSearchParams(new FormData(e.target))});msg(await r.text())};
load().catch(()=>msg('Could not read the book list.'));
</script></html>)HTML";
