// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT
//
// Roxy brain over the LAN: the catalogue LFM2-2.6B GGUF pushed from a PC
// in 8 MiB chunks (the HTTP body cap), so a failed console-side download
// is not the only route. Chunks append to a .part file under
// LocalState\models\lfm2-2.6b\; finalize checks exact size, GGUF magic
// and the catalogue SHA-256 pin before promoting it, after which the
// catalogue reports installed and Nyx mode selects it. Persona and other
// LocalState are untouched. WinRT-free and header-only so the constants,
// offset parsing and upload page are host-tested; uwp/api-server.cpp
// only moves bytes and hashes the file.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace xllama {

inline constexpr std::string_view kNyxBrainId = "lfm2-2.6b";
inline constexpr std::string_view kNyxBrainFile = "LFM2-2.6B-Q4_K_M.gguf";
inline constexpr std::string_view kNyxBrainPartFile = "LFM2-2.6B-Q4_K_M.gguf.part";
inline constexpr std::string_view kNyxBrainLicenseFile = "LICENSE";
inline constexpr std::uint64_t kNyxBrainBytes = 1563668704ULL;
inline constexpr std::uint64_t kNyxBrainLicenseBytes = 10644ULL;
inline constexpr std::string_view kNyxBrainSha256 =
    "384bc877b6c37064982f96885bef69e4475919f5969218ed4e3b9399ae0340df";
inline constexpr std::string_view kNyxBrainLicenseSha256 =
    "61d7e939a05911c765b7e98ffaa1ab5ca6c0174a65350766c25cb10197d19fc8";
inline constexpr std::size_t kNyxBrainChunkMaxBytes = 8 * 1024 * 1024;

// ?offset=<bytes> from a chunk request's query. Digits only, bounded by
// the brain size; anything else is no offset (the handler answers 400).
inline std::optional<std::uint64_t> nyx_brain_query_offset(std::string_view query) {
    const std::string_view key = "offset=";
    std::size_t at = query.find(key);
    if (at == std::string_view::npos)
        return std::nullopt;
    if (at > 0 && query[at - 1] != '&')
        return std::nullopt;
    at += key.size();
    std::uint64_t value = 0;
    bool any = false;
    for (; at < query.size() && query[at] != '&'; ++at) {
        if (query[at] < '0' || query[at] > '9')
            return std::nullopt;
        any = true;
        value = value * 10 + static_cast<std::uint64_t>(query[at] - '0');
        if (value > kNyxBrainBytes)
            return std::nullopt;
    }
    if (!any)
        return std::nullopt;
    return value;
}

inline std::string nyx_brain_status_json(bool installed, std::uint64_t bytes,
                                         std::uint64_t part_bytes) {
    return std::string("{\"ok\":true,\"id\":\"") + std::string(kNyxBrainId) +
           "\",\"installed\":" + (installed ? "true" : "false") +
           ",\"bytes\":" + std::to_string(bytes) +
           ",\"part_bytes\":" + std::to_string(part_bytes) +
           ",\"total_bytes\":" + std::to_string(kNyxBrainBytes) +
           ",\"sha256\":\"" + std::string(kNyxBrainSha256) + "\"}";
}

// The PC upload page (GET /api/nyx/brain/upload): pick the GGUF, it is
// sliced into 8 MiB chunks and PUT sequentially with resume from the
// server's part_bytes, then finalize promotes it. Same-origin XHR; the
// token, when one is set, is asked for once and kept in the page only.
inline std::string nyx_brain_upload_page() {
    return R"HTML(<!DOCTYPE html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Roxy brain upload</title>
<style>body{background:#120a20;color:#f3eaff;font:18px sans-serif;margin:0;padding:24px}
.card{max-width:640px;margin:auto;background:rgba(24,12,44,.94);border:1px solid #5b2ea6;
border-radius:16px;padding:24px}h1{font-size:26px;margin:0 0 8px}.hint{color:#b9a8d9;font-size:15px}
button{background:#5b2ea6;color:#fff;border:0;border-radius:999px;padding:12px 22px;
font:600 17px sans-serif;cursor:pointer;margin:14px 8px 0 0}
#bar{height:18px;background:#241243;border-radius:999px;overflow:hidden;display:none;margin-top:16px}
#fill{height:100%;width:0;background:#ff79c6}#msg{margin-top:14px;white-space:pre-wrap}
input[type=file]{margin-top:14px;color:#f3eaff}</style></head><body><div class="card">
<h1>Roxy brain upload</h1>
<div class="hint">Upload LFM2-2.6B-Q4_K_M.gguf (1,563,668,704 bytes) from this PC in
8 MiB chunks. Interrupted uploads resume from the bytes the Xbox already holds.
The file is SHA-256 checked against the catalogue pin before it becomes her brain.</div>
<p id="cur">Checking brain…</p>
<input type="file" id="f" accept=".gguf">
<div><button id="up">Upload brain</button></div>
<div id="bar"><div id="fill"></div></div><div id="msg"></div></div>
<script>
var token='';
function hdr(x){if(token)x.setRequestHeader('Authorization','Bearer '+token);return x;}
function msg(t){document.getElementById('msg').textContent=t;}
function req(method,url,body,cb){
  var x=new XMLHttpRequest();x.open(method,url,true);hdr(x);
  x.onload=function(){cb(x.status,x.responseText);};
  x.onerror=function(){cb(0,'');};
  x.send(body||null);
}
function refresh(cb){
  req('GET','/api/nyx/brain',null,function(st,txt){
    if(st===401&&!token){token=prompt('LAN API token')||'';refresh(cb);return;}
    var s=null;try{s=JSON.parse(txt);}catch(e){}
    document.getElementById('cur').textContent=s?
      (s.installed?'Brain installed ('+(s.bytes/1048576).toFixed(0)+' MiB).':
       'Brain not installed. Partial: '+(s.part_bytes/1048576).toFixed(1)+' MiB of '+
       (s.total_bytes/1048576).toFixed(0)+' MiB.'):'Brain state unknown';
    if(cb)cb(s);
  });
}
document.getElementById('up').onclick=function(){
  var f=document.getElementById('f').files[0];
  if(!f){msg('Pick the .gguf file first.');return;}
  refresh(function(s){
    if(!s){msg('Xbox not answering.');return;}
    if(f.size!==s.total_bytes){msg('Wrong size: '+f.size+' bytes, expected '+
      s.total_bytes+'. This page only takes the catalogue LFM2-2.6B-Q4_K_M.gguf.');return;}
    var bar=document.getElementById('bar'),fill=document.getElementById('fill');
    bar.style.display='block';
    var off=s.part_bytes||0;
    function step(){
      fill.style.width=Math.floor(off/f.size*100)+'%';
      if(off>=f.size){
        msg('All chunks in — verifying SHA-256 on the Xbox…');
        req('POST','/api/nyx/brain/finalize',null,function(st,txt){
          if(st===200){fill.style.width='100%';
            msg('Done — brain installed. Roxy selects it in Nyx mode.');refresh();}
          else msg('Finalize refused ('+st+'): '+txt);
        });
        return;
      }
      msg('Uploading '+(off/1048576).toFixed(0)+' / '+(f.size/1048576).toFixed(0)+' MiB…');
      var end=Math.min(off+8*1024*1024,f.size);
      req('PUT','/api/nyx/brain/chunk?offset='+off,f.slice(off,end),function(st,txt){
        if(st===200){off=end;step();}
        else if(st===409){msg('Offset mismatch, resyncing…');refresh(function(s2){
          off=s2?s2.part_bytes:0;step();});}
        else if(st===401&&!token){token=prompt('LAN API token')||'';
          msg('Token set — tap Upload again.');}
        else msg('Chunk refused ('+st+'): '+txt);
      });
    }
    step();
  });
};
refresh();
</script></body></html>
)HTML";
}

} // namespace xllama
