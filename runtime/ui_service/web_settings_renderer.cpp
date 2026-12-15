#include "ui_service/web_settings_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "ark/core/json.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kSettingsWebOwner = "__ark.settings_web";

const char* control_type_name(SettingControlType t) noexcept {
    switch (t) {
        case SettingControlType::Toggle: return "toggle";
        case SettingControlType::Slider: return "slider";
        case SettingControlType::ActionButton: return "action";
        case SettingControlType::TextDisplay: return "display";
        case SettingControlType::TextInput: return "text_input";
        case SettingControlType::Submenu: return "submenu";
        case SettingControlType::FilePicker: return "file_picker";
        case SettingControlType::Header: return "header";
    }
    return "toggle";
}

struct SubmenuEntry {
    std::string id;
    std::string title;
};

struct WebSettingsSession {
    IWebViewPort* webview = nullptr;
    ISettingsPort* settings = nullptr;
    SettingTarget target = SettingTarget::ModConfig;
    std::string mod_id;
    std::string title;
    std::string theme;
    std::function<void()> on_close;
    std::function<void(const std::string&, std::function<void(bool, const std::string&)>)> file_picker;
    std::function<std::string(std::string_view)> localize_text;

    std::mutex mutex;
    std::string active_category;
    std::vector<SubmenuEntry> submenu_stack;

    std::string tr(std::string_view text) const {
        if (localize_text) return localize_text(text);
        return std::string(text);
    }

    std::string build_state_json() {
        std::lock_guard lock(mutex);
        std::vector<SettingCategorySpec> cats =
            (target == SettingTarget::ModConfig) ? settings->mod_categories(mod_id) : settings->categories();

        if (active_category.empty() && !cats.empty()) {
            active_category = cats.front().id;
        } else if (!active_category.empty() && !cats.empty()) {
            const bool found = std::any_of(cats.begin(), cats.end(), [&](const auto& c) {
                return c.id == active_category;
            });
            if (!found) active_category = cats.front().id;
        }

        const std::string cur_sub = submenu_stack.empty() ? std::string{} : submenu_stack.back().id;
        std::vector<SettingItemSnapshot> items =
            (target == SettingTarget::ModConfig)
                ? settings->mod_item_snapshots_in_submenu(mod_id, active_category, cur_sub)
                : settings->all_item_snapshots_in_submenu(active_category, cur_sub);

        std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
            return a.spec.order < b.spec.order;
        });

        using core::json::JsonArray;
        using core::json::JsonObject;
        using core::json::JsonVal;

        JsonArray cat_arr;
        for (const auto& c : cats) {
            JsonObject co;
            co.emplace_back("id", JsonVal{c.id});
            co.emplace_back("label", JsonVal{tr(c.label.empty() ? c.id : c.label)});
            cat_arr.emplace_back(JsonVal{std::move(co)});
        }

        JsonArray sub_arr;
        for (const auto& s : submenu_stack) {
            JsonObject so;
            so.emplace_back("id", JsonVal{s.id});
            so.emplace_back("title", JsonVal{tr(s.title.empty() ? s.id : s.title)});
            sub_arr.emplace_back(JsonVal{std::move(so)});
        }

        JsonArray item_arr;
        for (const auto& snap : items) {
            const auto& sp = snap.spec;
            JsonObject io;
            io.emplace_back("id", JsonVal{sp.id});
            io.emplace_back("type", JsonVal{std::string(control_type_name(sp.type))});
            io.emplace_back("title", JsonVal{tr(sp.title.empty() ? sp.id : sp.title)});
            io.emplace_back("description", JsonVal{tr(sp.description)});
            io.emplace_back("hint", JsonVal{tr(sp.hint)});
            io.emplace_back("target_submenu_id", JsonVal{sp.target_submenu_id});
            io.emplace_back("file_mime", JsonVal{sp.file_mime});
            io.emplace_back("is_integer", JsonVal{sp.is_integer});
            io.emplace_back("requires_restart", JsonVal{sp.requires_restart});
            io.emplace_back("min_value", JsonVal{static_cast<double>(sp.min_value)});
            io.emplace_back("max_value", JsonVal{static_cast<double>(sp.max_value)});
            io.emplace_back("step", JsonVal{static_cast<double>(sp.step)});
            io.emplace_back("cur_option", JsonVal{static_cast<double>(snap.cur_option)});
            io.emplace_back("cur_float", JsonVal{static_cast<double>(snap.cur_float)});
            io.emplace_back("cur_text", JsonVal{snap.cur_text});

            JsonArray opts_arr;
            for (const auto& opt : sp.options) {
                opts_arr.emplace_back(JsonVal{tr(opt)});
            }
            io.emplace_back("options", JsonVal{std::move(opts_arr)});
            item_arr.emplace_back(JsonVal{std::move(io)});
        }

        JsonObject root;
        root.emplace_back("title", JsonVal{tr(title)});
        root.emplace_back("mod_id", JsonVal{mod_id});
        root.emplace_back("theme", JsonVal{theme});
        root.emplace_back("target", JsonVal{std::string(target == SettingTarget::ModConfig ? "mod" : "native")});
        root.emplace_back("active_category", JsonVal{active_category});
        root.emplace_back("categories", JsonVal{std::move(cat_arr)});
        root.emplace_back("submenu_stack", JsonVal{std::move(sub_arr)});
        root.emplace_back("items", JsonVal{std::move(item_arr)});
        root.emplace_back("has_file_picker", JsonVal{static_cast<bool>(file_picker)});
        return core::json::serialize(JsonVal{std::move(root)});
    }
};

const char* settings_html_template() {
    return R"ARKHTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no,viewport-fit=cover">
<title>ArkModLoader Settings</title>
<style>
:root{
  --bg:#e6dfef; --surface:#f3eef8; --card:#faf7fd; --card-hover:#eee6f5;
  --border:#c9bdd6; --accent:#76548f; --accent-strong:#59406e;
  --ok:#1e8652; --warn:#ac6616; --text:#302442; --muted:#665a7c;
  --hdr-bg:linear-gradient(135deg,#52405f,#302442); --hdr-border:#aa8fbd; --hdr-text:#faf7fd;
  --card-accent:#aa8fbd; --seg-bg:#ece4f4; --seg-active-bg:var(--accent-strong);
  --btn-bg:linear-gradient(135deg,#7a5a91,var(--accent-strong));
  --toast-bg:rgba(48,36,66,.96); --toast-border:#aa8fbd; --toast-text:#faf7fd;
  --radius:3px; --card-radius:3px; --shell-radius:0px;
}
body[data-theme="studio_light"]{
  --bg:#f2f5fe; --surface:rgba(255,255,255,.94); --card:#ffffff; --card-hover:#eef2ff;
  --border:rgba(45,62,110,.14); --accent:#4c64e8; --accent-strong:#3f55d6;
  --ok:#10b981; --warn:#d97706; --text:#161d34; --muted:#566487;
  --hdr-bg:linear-gradient(135deg,#eef2ff 0%,#ffffff 55%,#e8eeff 100%); --hdr-border:rgba(76,100,232,.28); --hdr-text:#161d34;
  --card-accent:#4c64e8; --seg-bg:#edf1fb; --seg-active-bg:linear-gradient(135deg,#4c64e8,#6f5ce8);
  --btn-bg:linear-gradient(135deg,#4c64e8,#6f5ce8);
  --toast-bg:rgba(22,29,52,.94); --toast-border:rgba(111,134,255,.45); --toast-text:#f8faff;
  --radius:9px; --card-radius:12px; --shell-radius:16px;
}
body[data-theme="studio_dark"]{
  --bg:#12172a; --surface:rgba(22,28,48,.96); --card:#1b223b; --card-hover:#232c4c;
  --border:rgba(164,186,255,.16); --accent:#7388ff; --accent-strong:#5f74f2;
  --ok:#34d399; --warn:#fbbf24; --text:#f1f5ff; --muted:#97a6cc;
  --hdr-bg:linear-gradient(135deg,#181f38 0%,#13182d 60%,#1c2342 100%); --hdr-border:rgba(130,152,255,.32); --hdr-text:#f1f5ff;
  --card-accent:#7388ff; --seg-bg:#242e4f; --seg-active-bg:linear-gradient(135deg,#6f84ff,#8e74ff);
  --btn-bg:linear-gradient(135deg,#6f84ff,#8e74ff);
  --toast-bg:rgba(241,245,255,.96); --toast-border:rgba(115,136,255,.4); --toast-text:#13182d;
  --radius:9px; --card-radius:12px; --shell-radius:16px;
}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent;}
html,body{margin:0;padding:0;width:100%;height:100%;background:#3a294a;color:var(--text);
  font-family:-apple-system,BlinkMacSystemFont,"SF Pro Display","Noto Sans CJK SC","PingFang SC","Segoe UI",Roboto,sans-serif;
  overflow:hidden;user-select:none;}
body[data-theme="studio_light"],body[data-theme="studio_dark"]{background:transparent;}
.app{display:flex;flex-direction:column;width:100%;height:100%;padding:0;background:var(--bg);
  border-radius:var(--shell-radius);overflow:hidden;}
body[data-theme="studio_light"] .app,body[data-theme="studio_dark"] .app{
  border:1px solid var(--border);box-shadow:0 22px 60px rgba(14,20,48,.34);}
.header{display:flex;align-items:center;gap:10px;padding:12px 16px;
  background:var(--hdr-bg);color:var(--hdr-text);border-bottom:2px solid var(--hdr-border);}
.header-title{flex:1;min-width:0;font-size:16px;font-weight:800;letter-spacing:.25px;
  white-space:nowrap;overflow:hidden;text-overflow:ellipsis;}
.icon-btn{background:var(--surface);color:var(--text);border:1px solid var(--border);
  border-radius:var(--radius);padding:6px 12px;font-size:13px;font-weight:700;cursor:pointer;}
.icon-btn:active{transform:scale(.96);opacity:.86;}
.header .icon-btn{background:rgba(255,255,255,.14);color:var(--hdr-text);border-color:rgba(202,181,219,.45);}
body[data-theme="studio_light"] .header .icon-btn{background:#fff;color:var(--text);border-color:var(--border);}
body[data-theme="studio_dark"] .header .icon-btn{background:rgba(115,136,255,.14);color:var(--text);border-color:rgba(130,152,255,.32);}
.tabs{display:flex;gap:8px;padding:8px 16px;overflow-x:auto;background:var(--surface);
  border-bottom:1px solid var(--border);}
.tab{flex:0 0 auto;padding:6px 14px;border-radius:var(--radius);font-size:13px;font-weight:700;
  background:transparent;color:var(--muted);border:1px solid transparent;cursor:pointer;}
.tab.active{background:rgba(76,100,232,.14);color:var(--accent);border-color:var(--accent);}
.search-bar{padding:8px 16px 0;background:var(--bg);}
.search-input{width:100%;padding:8px 12px;border-radius:10px;border:1px solid var(--border);
  background:var(--surface);color:var(--text);font-size:13px;outline:none;}
.search-input:focus{border-color:var(--accent);}
.list{flex:1;overflow-y:auto;padding:12px 16px 20px;display:flex;flex-direction:column;gap:10px;}
.section-hdr{font-size:12px;font-weight:800;text-transform:uppercase;letter-spacing:.8px;
  color:var(--accent);padding:8px 4px 2px;border-bottom:1px solid var(--border);}
.card{background:linear-gradient(110deg,var(--card),var(--surface));border:1px solid var(--border);border-left:3px solid var(--card-accent);border-radius:var(--card-radius);padding:12px 14px;
  display:flex;flex-direction:column;gap:8px;}
.row-top{display:flex;align-items:center;justify-content:space-between;gap:12px;flex-wrap:wrap;}
.meta{flex:1;min-width:180px;}
.item-title{font-size:14px;font-weight:700;display:flex;align-items:center;gap:6px;}
.badge-restart{font-size:10px;padding:2px 6px;border-radius:6px;background:rgba(217,119,6,.14);
  color:var(--warn);border:1px solid rgba(217,119,6,.36);}
.item-desc{font-size:12px;color:var(--muted);margin-top:3px;line-height:1.4;}
.seg{display:inline-flex;flex-wrap:wrap;gap:6px;}
.seg-btn{padding:6px 12px;border-radius:8px;font-size:12px;font-weight:700;
  background:var(--seg-bg);color:var(--text);border:1px solid var(--border);cursor:pointer;}
.seg-btn:active{opacity:.85;}
.seg-btn.active{background:var(--seg-active-bg);color:#fff;border-color:transparent;}
.slider-wrap{display:flex;align-items:center;gap:10px;min-width:200px;flex:0 1 280px;}
.slider-wrap input[type=range]{flex:1;accent-color:var(--accent);}
.slider-val{min-width:52px;text-align:right;font-family:monospace;font-size:13px;font-weight:700;color:var(--accent);}
.text-wrap{display:flex;gap:8px;width:100%;}
.text-wrap input{flex:1;padding:7px 10px;border-radius:8px;border:1px solid var(--border);
  background:var(--surface);color:var(--text);font-size:13px;user-select:text;}
.action-btn{padding:7px 14px;border-radius:8px;border:1px solid transparent;
  background:var(--btn-bg);color:#fff;
  font-size:12px;font-weight:700;cursor:pointer;}
.action-btn:active{transform:scale(.97);}
.display-pill{font-family:monospace;font-size:12px;padding:6px 10px;border-radius:8px;
  background:var(--seg-bg);border:1px solid var(--border);color:var(--text);word-break:break-all;user-select:text;}
.empty{text-align:center;color:var(--muted);padding:36px 12px;font-size:13px;}
.toast{position:fixed;bottom:18px;left:50%;transform:translateX(-50%);
  background:var(--toast-bg);border:1px solid var(--toast-border);color:var(--toast-text);
  box-shadow:0 6px 20px rgba(20,24,48,.32);
  padding:8px 16px;border-radius:999px;font-size:12px;font-weight:700;opacity:0;pointer-events:none;transition:opacity .18s;}
.toast.show{opacity:1;}
</style>
</head>
<body>
<div class="app">
  <div class="header">
    <button id="backBtn" class="icon-btn" style="display:none">&larr; 返回</button>
    <div id="title" class="header-title">配置</div>
    <button id="closeBtn" class="icon-btn">关闭 &times;</button>
  </div>
  <div id="tabs" class="tabs" style="display:none"></div>
  <div id="searchWrap" class="search-bar" style="display:none">
    <input id="searchInput" class="search-input" type="search" placeholder="搜索设置项...">
  </div>
  <div id="list" class="list"></div>
</div>
<div id="toast" class="toast"></div>
<script>
(function(){
  var state = null, filterText = '', toastTimer = null;
  function showToast(msg){
    var el = document.getElementById('toast');
    el.textContent = msg; el.classList.add('show');
    clearTimeout(toastTimer);
    toastTimer = setTimeout(function(){ el.classList.remove('show'); }, 1800);
  }
  function fmtNum(v, isInt){ return isInt ? String(Math.round(v)) : Number(v).toFixed(2); }
  function render(){
    if(!state) return;
    if(state.theme === 'studio_light' || state.theme === 'studio_dark'){
      document.body.setAttribute('data-theme', state.theme);
    } else {
      document.body.removeAttribute('data-theme');
    }
    var sub = state.submenu_stack || [];
    var titleEl = document.getElementById('title');
    var backBtn = document.getElementById('backBtn');
    titleEl.textContent = sub.length ? (state.title + ' / ' + sub[sub.length-1].title) : (state.title || '配置');
    backBtn.style.display = sub.length ? 'inline-block' : 'none';

    var tabsEl = document.getElementById('tabs');
    var cats = state.categories || [];
    if(cats.length > 1 && !sub.length){
      tabsEl.style.display = 'flex';
      tabsEl.innerHTML = '';
      cats.forEach(function(c){
        var b = document.createElement('button');
        b.className = 'tab' + (c.id === state.active_category ? ' active' : '');
        b.textContent = c.label;
        b.onclick = function(){ invokeAndRender('set_category', {category: c.id}); };
        tabsEl.appendChild(b);
      });
    } else {
      tabsEl.style.display = 'none';
    }

    var allItems = state.items || [];
    document.getElementById('searchWrap').style.display = allItems.length > 6 ? 'block' : 'none';
    var q = filterText.trim().toLowerCase();
    var items = q ? allItems.filter(function(it){
      return (it.title||'').toLowerCase().indexOf(q) >= 0 || (it.description||'').toLowerCase().indexOf(q) >= 0;
    }) : allItems;

    var listEl = document.getElementById('list');
    listEl.innerHTML = '';
    if(!items.length){
      var empty = document.createElement('div');
      empty.className = 'empty';
      empty.textContent = q ? '没有匹配的设置项' : '暂无可配置项';
      listEl.appendChild(empty);
      return;
    }

    items.forEach(function(it){
      if(it.type === 'header'){
        var h = document.createElement('div');
        h.className = 'section-hdr';
        h.textContent = it.title;
        listEl.appendChild(h);
        return;
      }
      var card = document.createElement('div');
      card.className = 'card';
      var top = document.createElement('div');
      top.className = 'row-top';
      var meta = document.createElement('div');
      meta.className = 'meta';
      var t = document.createElement('div');
      t.className = 'item-title';
      t.textContent = it.title;
      if(it.requires_restart){
        var badge = document.createElement('span');
        badge.className = 'badge-restart';
        badge.textContent = '需重启';
        t.appendChild(badge);
      }
      meta.appendChild(t);
      if(it.description){
        var d = document.createElement('div');
        d.className = 'item-desc';
        d.textContent = it.description;
        meta.appendChild(d);
      }
      top.appendChild(meta);

      if(it.type === 'toggle'){
        var seg = document.createElement('div');
        seg.className = 'seg';
        var opts = (it.options && it.options.length) ? it.options : ['关闭','开启'];
        opts.forEach(function(label, idx){
          var b = document.createElement('button');
          b.className = 'seg-btn' + (idx === it.cur_option ? ' active' : '');
          b.textContent = label;
          b.onclick = function(){ invokeAndRender('set_option', {id: it.id, option: idx}); };
          seg.appendChild(b);
        });
        top.appendChild(seg);
        card.appendChild(top);
      } else if(it.type === 'slider'){
        var sw = document.createElement('div');
        sw.className = 'slider-wrap';
        var inp = document.createElement('input');
        inp.type = 'range';
        inp.min = String(it.min_value);
        inp.max = String(it.max_value);
        inp.step = it.step > 0 ? String(it.step) : (it.is_integer ? '1' : '0.01');
        inp.value = String(it.cur_float);
        var val = document.createElement('span');
        val.className = 'slider-val';
        val.textContent = fmtNum(it.cur_float, it.is_integer);
        inp.oninput = function(){ val.textContent = fmtNum(parseFloat(inp.value), it.is_integer); };
        inp.onchange = function(){ invokeAndRender('set_float', {id: it.id, value: parseFloat(inp.value)}); };
        sw.appendChild(inp); sw.appendChild(val);
        top.appendChild(sw);
        card.appendChild(top);
      } else if(it.type === 'action'){
        var ab = document.createElement('button');
        ab.className = 'action-btn';
        ab.textContent = (it.options && it.options[0]) ? it.options[0] : '执行';
        ab.onclick = function(){ invokeAndRender('trigger_action', {id: it.id}); showToast('已执行: ' + it.title); };
        top.appendChild(ab);
        card.appendChild(top);
      } else if(it.type === 'submenu'){
        var sb = document.createElement('button');
        sb.className = 'icon-btn';
        sb.textContent = ((it.options && it.options[0]) ? it.options[0] : '进入') + ' ›';
        sb.onclick = function(){ invokeAndRender('enter_submenu', {id: it.id, submenu_id: it.target_submenu_id, title: it.title}); };
        top.appendChild(sb);
        card.appendChild(top);
      } else if(it.type === 'display'){
        card.appendChild(top);
        var pill = document.createElement('div');
        pill.className = 'display-pill';
        pill.textContent = it.cur_text || '(空)';
        card.appendChild(pill);
      } else if(it.type === 'text_input'){
        card.appendChild(top);
        var tw = document.createElement('div');
        tw.className = 'text-wrap';
        var ti = document.createElement('input');
        ti.type = 'text';
        ti.value = it.cur_text || '';
        ti.placeholder = it.hint || '';
        var save = document.createElement('button');
        save.className = 'action-btn';
        save.textContent = '保存';
        var commit = function(){ invokeAndRender('set_text', {id: it.id, value: ti.value}); showToast('已保存'); };
        save.onclick = commit;
        ti.onkeydown = function(e){ if(e.key === 'Enter') commit(); };
        tw.appendChild(ti); tw.appendChild(save);
        card.appendChild(tw);
      } else if(it.type === 'file_picker'){
        var pb = document.createElement('button');
        pb.className = 'action-btn';
        pb.textContent = '选择文件';
        pb.onclick = function(){ invokeAndRender('pick_file', {id: it.id, mime: it.file_mime || '*/*'}); };
        top.appendChild(pb);
        card.appendChild(top);
        if(it.cur_text){
          var fp = document.createElement('div');
          fp.className = 'display-pill';
          fp.textContent = it.cur_text;
          card.appendChild(fp);
        }
      }
      listEl.appendChild(card);
    });
  }

  function invokeAndRender(method, payload){
    if(!window.arkWeb) return;
    window.arkWeb.invoke(method, payload || {}).then(function(next){
      if(next && typeof next === 'object'){ state = next; render(); }
    }).catch(function(err){ showToast(String(err && err.message || err)); });
  }

  document.getElementById('closeBtn').onclick = function(){ if(window.arkWeb) window.arkWeb.close('user_close'); };
  document.getElementById('backBtn').onclick = function(){ invokeAndRender('go_back', {}); };
  document.getElementById('searchInput').oninput = function(e){ filterText = e.target.value || ''; render(); };

  var booted = false;
  function boot(){
    if(booted || !window.arkWeb) return;
    booted = true;
    if(window.arkWeb.initialData){ state = window.arkWeb.initialData; render(); }
    else { invokeAndRender('get_state', {}); }
    window.arkWeb.on('settings:refresh', function(){ invokeAndRender('get_state', {}); });
    window.arkWeb.on('ark:back', function(){
      if(state && state.submenu_stack && state.submenu_stack.length){
        invokeAndRender('go_back', {});
      } else {
        window.arkWeb.close('back_pressed');
      }
    });
    window.arkWeb.ready();
  }
  if(window.arkWeb) boot();
  else window.addEventListener('arkWebReady', boot);
})();
</script>
</body>
</html>)ARKHTML";
}

} // namespace

WebSettingsOpenResult open_web_settings_view(IWebViewPort& webview,
                                             ISettingsPort& settings,
                                             WebSettingsOpenOptions opts) {
    WebSettingsOpenResult out;
    if (!webview.is_backend_available()) {
        out.error = "OS WebView backend is unavailable";
        return out;
    }
    if (opts.target == SettingTarget::ModConfig) {
        if (opts.mod_id.empty() || !settings.has_mod_config(opts.mod_id)) {
            out.error = "Mod has no registered settings";
            return out;
        }
    }

    auto session = std::make_shared<WebSettingsSession>();
    session->webview = &webview;
    session->settings = &settings;
    session->target = opts.target;
    session->mod_id = opts.mod_id;
    session->title = opts.title.empty()
                         ? (opts.target == SettingTarget::ModConfig ? (opts.mod_id + " · 配置")
                                                                    : std::string("ArkModLoader · Mod 设定"))
                         : opts.title;
    session->on_close = std::move(opts.on_close);
    session->file_picker = std::move(opts.file_picker);
    session->localize_text = std::move(opts.localize_text);
    session->active_category = opts.initial_category;
    session->theme = opts.theme;
    const bool is_studio_theme = (opts.theme == "studio_light" || opts.theme == "studio_dark");

    WebViewOpenSpec spec;
    spec.owner_mod_id = std::string(kSettingsWebOwner);
    spec.inline_html = settings_html_template();
    spec.title = session->title;
    spec.initial_data_json = session->build_state_json();
    spec.mode = WebViewMode::Modal;
    spec.width_ratio = 0.88f;
    spec.height_ratio = 0.86f;
    spec.transparent = is_studio_theme;
    spec.backdrop_dismiss = true;
    spec.close_on_back = false; /* Managed by JS to step back through submenus first */
    spec.close_on_gameplay = true;

    WebViewCallbacks cbs;
    cbs.on_close = [session](uint64_t, const std::string& reason) {
        if (reason != "closed_silent" && session->on_close) {
            auto fn = std::move(session->on_close);
            fn();
        }
    };
    cbs.on_invoke = [session](uint64_t handle, uint64_t req_id, const std::string& method,
                              const std::string& payload_json) {
        auto parsed = core::json::parse(payload_json);
        auto get_str = [&](std::string_view k) -> std::string {
            if (!parsed || !parsed->is_obj()) return {};
            const auto* v = parsed->find(k);
            return v ? v->as_str() : std::string{};
        };

        if (method == "get_state") {
            (void)session->webview->reply(handle, req_id, true, session->build_state_json());
            return;
        }
        if (method == "set_category") {
            {
                std::lock_guard lock(session->mutex);
                session->active_category = get_str("category");
                session->submenu_stack.clear();
            }
            (void)session->webview->reply(handle, req_id, true, session->build_state_json());
            return;
        }
        if (method == "enter_submenu") {
            const std::string item_id = get_str("id");
            const std::string sub_id = get_str("submenu_id");
            const std::string sub_title = get_str("title");
            if (!item_id.empty()) {
                if (session->target == SettingTarget::ModConfig) {
                    (void)session->settings->trigger_mod_action(session->mod_id, item_id);
                } else {
                    (void)session->settings->trigger_action(item_id);
                }
            }
            if (!sub_id.empty()) {
                std::lock_guard lock(session->mutex);
                session->submenu_stack.push_back(SubmenuEntry{sub_id, sub_title});
            }
            (void)session->webview->reply(handle, req_id, true, session->build_state_json());
            return;
        }
        if (method == "go_back") {
            {
                std::lock_guard lock(session->mutex);
                if (!session->submenu_stack.empty()) session->submenu_stack.pop_back();
            }
            (void)session->webview->reply(handle, req_id, true, session->build_state_json());
            return;
        }
        if (method == "set_option") {
            const std::string id = get_str("id");
            const int32_t opt = (parsed && parsed->find("option"))
                                    ? static_cast<int32_t>(parsed->find("option")->as_int(0))
                                    : 0;
            const bool ok = (session->target == SettingTarget::ModConfig)
                                ? session->settings->set_mod_option(session->mod_id, id, opt)
                                : session->settings->set_option(id, opt);
            if (ok) (void)session->settings->save_persisted();
            (void)session->webview->reply(handle, req_id, ok,
                                          ok ? session->build_state_json() : "\"Failed updating option\"");
            return;
        }
        if (method == "set_float") {
            const std::string id = get_str("id");
            const float val = (parsed && parsed->find("value"))
                                  ? static_cast<float>(parsed->find("value")->as_num(0.0))
                                  : 0.0f;
            const bool ok = (session->target == SettingTarget::ModConfig)
                                ? session->settings->set_mod_float(session->mod_id, id, val)
                                : session->settings->set_float(id, val);
            if (ok) (void)session->settings->save_persisted();
            (void)session->webview->reply(handle, req_id, ok,
                                          ok ? session->build_state_json() : "\"Failed updating slider\"");
            return;
        }
        if (method == "set_text") {
            const std::string id = get_str("id");
            const std::string val = get_str("value");
            const bool ok = (session->target == SettingTarget::ModConfig)
                                ? session->settings->set_mod_text(session->mod_id, id, val)
                                : session->settings->set_text(id, val);
            if (ok) (void)session->settings->save_persisted();
            (void)session->webview->reply(handle, req_id, ok,
                                          ok ? session->build_state_json() : "\"Failed updating text\"");
            return;
        }
        if (method == "trigger_action") {
            const std::string id = get_str("id");
            const bool ok = (session->target == SettingTarget::ModConfig)
                                ? session->settings->trigger_mod_action(session->mod_id, id)
                                : session->settings->trigger_action(id);
            if (session->webview->is_open(handle)) {
                (void)session->webview->reply(handle, req_id, ok,
                                              ok ? session->build_state_json() : "\"Action failed\"");
            }
            return;
        }
        if (method == "pick_file") {
            const std::string id = get_str("id");
            const std::string mime = get_str("mime");
            if (!session->file_picker) {
                (void)session->webview->reply(handle, req_id, false, "\"File picker unavailable\"");
                return;
            }
            session->file_picker(mime.empty() ? std::string("*/*") : mime,
                                 [session, handle, req_id, id](bool ok, const std::string& path) {
                                     if (ok && !path.empty()) {
                                         if (session->target == SettingTarget::ModConfig) {
                                             (void)session->settings->set_mod_text(session->mod_id, id, path);
                                         } else {
                                             (void)session->settings->set_text(id, path);
                                         }
                                         (void)session->settings->save_persisted();
                                     }
                                     (void)session->webview->reply(handle, req_id, true, session->build_state_json());
                                 });
            return;
        }

        (void)session->webview->reply(handle, req_id, false, "\"Unknown settings RPC method\"");
    };

    const auto opened = webview.open(std::move(spec), std::move(cbs));
    out.handle = opened.handle;
    out.error = opened.error;
    return out;
}

} // namespace ark::runtime
