#ifndef NCOS_HTTP_UI_H
#define NCOS_HTTP_UI_H

/*
 * Compact Bare-Metal Web Terminal Dashboard for NC-OS (GET /ui).
 *
 * Exact buffer limits in net/net.c & tests/host_tests.c:
 *   - net_rpc_poll_once():       static char hresp[1400] (single TCP segment)
 *   - net_build_tcp():           rejects payload_len > 1400U
 *   - tests/host_tests.c:        char hresp[1400]
 *   - HTTP/1.0 response headers: ~100 bytes
 *   - net_http_handle_request(): char body[1220] -> max body <= 1219 bytes
 *
 * Fits inside both body[1220] and a single-segment hresp[1400] response.
 * Preserves exact substrings "NC-OS v0.26.0" (via NCOS_VERSION) and
 * "fetch('/exec'" required by tests/host_tests.c and tests/qemu_e2e.py.
 */

#define NCOS_HTTP_UI_HTML                                                      \
    "<!doctype html><meta charset=utf-8><title>NC-OS v" NCOS_VERSION "</title>" \
    "<style>"                                                                  \
    "body{font:13px monospace;background:#0d1117;color:#c9d1d9;margin:10px}"   \
    "h3{color:#58a6ff;margin:0}a{color:#79c0ff;margin-right:8px}"              \
    "input,textarea,button{background:#161b22;color:#7ee787;"                  \
    "border:1px solid #30363d;padding:3px;font:inherit}"                       \
    "pre,textarea{width:98%;background:#161b22;border:1px solid #30363d;"      \
    "padding:5px;margin:4px 0}"                                                \
    "</style>"                                                                 \
    "<h3>NC-OS v" NCOS_VERSION " (" NCOS_ARCH ")</h3>"                         \
    "<div id=s></div>"                                                         \
    "<a href=/status>status</a><a href=/ps>ps</a>"                             \
    "<a href=/ls>ls</a><a href=/ask?q=memory>ask</a>"                          \
    "<form onsubmit=\"fetch('/exec',{method:'POST',body:c.value})"             \
    ".then(r=>r.json()).then(d=>o.textContent=d.output||d.error);return!1\">"  \
    "<input id=c size=26 value=uname><button>Run</button></form>"              \
    "<pre id=o></pre>"                                                         \
    "<input id=fp size=22 value=/etc/motd>"                                    \
    "<button onclick=\"J('/file?p='+encodeURIComponent(fp.value),0,"           \
    "d=>fb.value=d.ok?d.content:d.error)\">Load</button>"                      \
    "<button onclick=\"J('/file',fp.value+'\\n'+fb.value,"                     \
    "d=>o.textContent=d.ok?'saved '+d.path:d.error)\">Save</button>"           \
    "<textarea id=fb rows=4></textarea>"                                       \
    "<script>"                                                                 \
    "const J=(u,b,f)=>fetch(u,b?{method:'POST',body:b}:0).then(r=>r.json()).then(f);" \
    "J('/status',0,d=>s.textContent='up '+d.uptime_ms+'ms t='+d.tasks+"        \
    "' h='+d.mem_used+'B p='+d.pmm_free+' r='+d.rag_facts)"                    \
    "</script>\n"

#endif /* NCOS_HTTP_UI_H */
