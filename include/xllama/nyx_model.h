// Copyright (c) 2024 Gianluca Mazza
// SPDX-License-Identifier: MIT
//
// Custom Roxy character model over the LAN (docs/api-endpoint.md, "Nyx
// custom model"): a user-supplied .glb replaces the baked nyx-model.glb.
// The upload lands in LocalState\nyx-renderer\nyx-model.glb — the same
// override slot the renderer patch route uses, so the WebView stream
// resolver serves it with no new plumbing, it survives an update-in-place
// (LocalState), and DELETE reverts to the baked model. WinRT-free and
// header-only so validation and the upload page are host-tested;
// uwp/api-server.cpp only moves the file.
#pragma once

#include "xllama/json_utils.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace xllama {

// Upload cap. The baked model is ~14 MiB; a Blender export with 4K
// textures runs larger. 64 MiB is what the WebView can parse on console
// without the stage dying; past it the route answers 413 and the export
// needs texture/vertex reduction (docs/api-endpoint.md).
inline constexpr std::size_t kNyxCustomModelMaxBytes = 64 * 1024 * 1024;
inline constexpr std::string_view kNyxCustomModelFile = "nyx-model.glb";
inline constexpr std::string_view kNyxCustomModelNameFile = "nyx-model-name.txt";

namespace detail {
inline std::uint32_t nyx_glb_u32(std::string_view body, std::size_t at) {
    return static_cast<std::uint32_t>(static_cast<unsigned char>(body[at])) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(body[at + 1])) << 8) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(body[at + 2])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(body[at + 3])) << 24);
}
} // namespace detail

// Why a body is not an acceptable character GLB, or "" when it is.
// Structural only: glTF binary header (magic, version 2, declared length
// is the body), a JSON chunk inside the body, and a skinned mesh somewhere
// in that JSON ("skins" + "meshes") — an animation-only or empty GLB would
// replace Roxy with nothing. Bone names are the renderer's retarget job.
inline std::string nyx_custom_model_error(std::string_view body) {
    if (body.empty())
        return "empty body: send the raw .glb bytes";
    if (body.size() > kNyxCustomModelMaxBytes)
        return "model larger than 64 MiB: reduce textures/vertices in the export";
    if (body.size() < 20 || body.compare(0, 4, "glTF") != 0)
        return "not a .glb: missing glTF binary magic (export as glTF Binary)";
    if (detail::nyx_glb_u32(body, 4) != 2)
        return "not a glTF 2.0 .glb";
    if (detail::nyx_glb_u32(body, 8) != body.size())
        return "truncated .glb: declared length does not match the upload";
    const std::uint32_t json_len = detail::nyx_glb_u32(body, 12);
    if (body.compare(16, 4, "JSON") != 0 || 20ull + json_len > body.size())
        return "malformed .glb: no JSON chunk inside the file";
    const std::string_view json = body.substr(20, json_len);
    if (json.find("\"meshes\"") == std::string_view::npos)
        return "model has no meshes";
    if (json.find("\"skins\"") == std::string_view::npos)
        return "model has no skin/rig: export with the armature and skinning";
    return {};
}

// The display name kept beside the model: the upload's ?name=, reduced to
// a bare file name of safe characters (it is echoed in JSON and the upload
// page, never used as a path). Empty when nothing usable remains.
inline std::string nyx_custom_model_name(std::string_view raw) {
    const std::size_t slash = raw.find_last_of("/\\");
    if (slash != std::string_view::npos)
        raw = raw.substr(slash + 1);
    std::string out;
    for (const char c : raw) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == ' ';
        if (ok && out.size() < 80)
            out.push_back(c);
    }
    while (!out.empty() && (out.front() == '.' || out.front() == ' '))
        out.erase(out.begin());
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

inline std::string nyx_custom_model_status_json(bool custom, std::uint64_t bytes,
                                                std::string_view name) {
    return std::string("{\"ok\":true,\"custom\":") + (custom ? "true" : "false") +
           ",\"bytes\":" + std::to_string(bytes) + ",\"name\":\"" + json_escape(std::string(name)) +
           "\",\"max_bytes\":" + std::to_string(kNyxCustomModelMaxBytes) + "}";
}

// The PC upload page (GET /api/nyx/model/upload): pick a .glb, watch the
// progress bar, revert to the baked model. Same-origin XHR PUT of the raw
// file; the server allows its own origin (api-server.cpp) and the token,
// when one is set, is asked for once and kept in the page only.
inline std::string nyx_custom_model_upload_page() {
    return R"HTML(<!DOCTYPE html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Roxy custom model</title>
<style>body{background:#120a20;color:#f3eaff;font:18px sans-serif;margin:0;padding:24px}
.card{max-width:640px;margin:auto;background:rgba(24,12,44,.94);border:1px solid #5b2ea6;
border-radius:16px;padding:24px}h1{font-size:26px;margin:0 0 8px}.hint{color:#b9a8d9;font-size:15px}
button{background:#5b2ea6;color:#fff;border:0;border-radius:999px;padding:12px 22px;
font:600 17px sans-serif;cursor:pointer;margin:14px 8px 0 0}button.alt{background:#33224d}
#bar{height:18px;background:#241243;border-radius:999px;overflow:hidden;display:none;margin-top:16px}
#fill{height:100%;width:0;background:#ff79c6}#msg{margin-top:14px;white-space:pre-wrap}
input[type=file]{margin-top:14px;color:#f3eaff}</style></head><body><div class="card">
<h1>Roxy custom model</h1>
<div class="hint">Upload a rigged .glb (glTF Binary, skinned, up to 64 MiB) from this PC.
It replaces Roxy on the Xbox within a few seconds and survives app updates.
Animation clips retarget by bone name; a humanoid rig (hips/spine/chest/neck/head,
arms, legs) works best. Revert brings the built-in model back.</div>
<p id="cur">Checking current model…</p>
<input type="file" id="f" accept=".glb,model/gltf-binary">
<div><button id="up">Upload model</button>
<button id="rev" class="alt">Revert to built-in</button></div>
<div id="bar"><div id="fill"></div></div><div id="msg"></div></div>
<script>
var token='';
function hdr(x){if(token)x.setRequestHeader('Authorization','Bearer '+token);return x;}
function msg(t){document.getElementById('msg').textContent=t;}
function refresh(){
  var x=new XMLHttpRequest();x.open('GET','/api/nyx/model',true);hdr(x);
  x.onload=function(){
    if(x.status===401&&!token){token=prompt('LAN API token')||'';refresh();return;}
    try{var s=JSON.parse(x.responseText);
      document.getElementById('cur').textContent=s.custom?
        ('Current: custom model '+(s.name||'')+' ('+(s.bytes/1048576).toFixed(1)+' MiB)'):
        'Current: built-in model';
    }catch(e){document.getElementById('cur').textContent='Current: unknown';}
  };
  x.onerror=function(){document.getElementById('cur').textContent='Xbox not answering';};
  x.send();
}
document.getElementById('up').onclick=function(){
  var f=document.getElementById('f').files[0];
  if(!f){msg('Pick a .glb file first.');return;}
  if(f.size>64*1024*1024){msg('Too big: '+(f.size/1048576).toFixed(1)+' MiB, cap is 64 MiB. '+
    'Reduce texture size / vertex count in the export.');return;}
  var bar=document.getElementById('bar'),fill=document.getElementById('fill');
  bar.style.display='block';fill.style.width='0';msg('Uploading '+f.name+'…');
  var x=new XMLHttpRequest();
  x.open('PUT','/api/nyx/model?name='+encodeURIComponent(f.name),true);hdr(x);
  x.upload.onprogress=function(e){if(e.lengthComputable)
    fill.style.width=Math.floor(e.loaded/e.total*100)+'%';};
  x.onload=function(){
    fill.style.width='100%';
    if(x.status===200){msg('Done — Roxy reloads on the Xbox in a few seconds.');refresh();}
    else if(x.status===401&&!token){token=prompt('LAN API token')||'';
      msg('Token set — tap Upload again.');}
    else msg('Refused ('+x.status+'): '+x.responseText);
  };
  x.onerror=function(){msg('Upload failed — is the Xbox app running?');};
  x.send(f);
};
document.getElementById('rev').onclick=function(){
  var x=new XMLHttpRequest();x.open('DELETE','/api/nyx/model',true);hdr(x);
  x.onload=function(){msg(x.status===200?'Reverted to the built-in model.':
    'Refused ('+x.status+'): '+x.responseText);refresh();};
  x.send();
};
refresh();
</script></body></html>
)HTML";
}

} // namespace xllama
