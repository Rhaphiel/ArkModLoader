(function(){
  var appState = { version: '', safe_mode: false, mods: [], status_text: '', ipc: null };
  var currentView = 'mods';
  var filterMode = 'all';
  var searchText = '';
  var detailModId = null;

  function setStatus(text){
    document.getElementById('statusText').textContent = text || '就绪';
  }

  function invoke(method, payload){
    if(!window.arkWeb) return Promise.reject(new Error('arkWeb unavailable'));
    return window.arkWeb.invoke(method, payload || {});
  }

  function refreshState(){
    return invoke('get_state', {}).then(function(st){
      if(st && typeof st === 'object'){
        appState = st;
        render();
      }
    }).catch(function(e){ setStatus(String(e && e.message || e)); });
  }

  function switchView(view){
    currentView = view;
    document.getElementById('viewMods').style.display = view === 'mods' ? 'flex' : 'none';
    document.getElementById('viewToolbox').style.display = view === 'toolbox' ? 'flex' : 'none';
    document.querySelectorAll('.nav-pill').forEach(function(el){
      el.classList.toggle('active', el.getAttribute('data-view') === view);
    });
  }

  function createToggleButton(m){
    var tog = document.createElement('button');
    var needsConsent = !!m.awaiting_consent;
    var targetEnabled = !!(m.quarantined || !m.enabled);
    var isPrimary = (!m.enabled) || !!m.quarantined || needsConsent;
    tog.className = 'btn ' + (m.incompatible_api ? 'btn-ghost' : (isPrimary ? 'btn-primary' : 'btn-secondary'));
    tog.textContent = m.incompatible_api ? '不兼容'
      : (needsConsent ? '授权启用'
      : (m.quarantined ? '重试' : (m.enabled ? '禁用' : '启用')));
    tog.disabled = !!m.incompatible_api;
    tog.onclick = function(){
      if(m.incompatible_api){
        setStatus((m.name || m.id) + ' API 不兼容: ' + (m.last_error || ''));
        return;
      }
      if(needsConsent && !tog.dataset.consentArmed){
        tog.dataset.consentArmed = '1';
        tog.className = 'btn btn-danger';
        tog.textContent = '确认授权';
        var ptxt = (m.pending_permissions && m.pending_permissions.length) ? m.pending_permissions.join(', ') : '';
        setStatus('再次点击「确认授权」同意 ' + (m.name || m.id) + ' 高危权限: ' + ptxt);
        return;
      }
      tog.disabled = true;
      invoke('toggle_mod', { id: m.id, enabled: targetEnabled, grant_consent: needsConsent }).then(function(res){
        if(res && res.message) setStatus(res.message);
        return refreshState();
      }).catch(function(e){ setStatus(String(e && e.message || e)); }).then(function(){
        tog.disabled = !!m.incompatible_api;
      });
    };
    return tog;
  }

  function appendDetailRow(body, label, value, codeText){
    var row = document.createElement('div');
    row.className = 'kv';
    var b = document.createElement('b'); b.textContent = label;
    var s = document.createElement('span'); s.textContent = value;
    if(codeText){
      var code = document.createElement('div');
      code.className = 'detail-code';
      code.textContent = codeText;
      s.appendChild(code);
    }
    row.appendChild(b); row.appendChild(s);
    body.appendChild(row);
  }

  function appendDetailAlert(body, kind, text){
    var box = document.createElement('div');
    box.className = 'detail-alert ' + (kind === 'err' ? 'detail-alert-err' : 'detail-alert-warn');
    box.textContent = text;
    body.appendChild(box);
  }

  function openDetail(m){
    detailModId = m.id;
    document.getElementById('dName').textContent = m.name || m.id;
    document.getElementById('dMeta').textContent = m.id + ' · v' + (m.version || '0.0.0');
    var body = document.getElementById('dBody');
    body.innerHTML = '';

    // Diagnostic / error / quarantine / restart alerts
    var diagLines = [];
    if(m.requires_restart){
      diagLines.push('需重启生效：状态变更需要重启游戏进程后完全生效（原生模块在进程退出前保持隔离）。');
    }
    if(m.last_error){
      diagLines.push('异常详情：' + m.last_error);
    } else if(m.quarantined){
      diagLines.push('已安全隔离：该 Mod 因启动或运行崩溃被隔离，可点击下方「重试」重新尝试加载。');
    }
    if(diagLines.length){
      appendDetailAlert(body, (m.quarantined || m.incompatible_api || m.last_error) ? 'err' : 'warn', diagLines.join('\n'));
    }

    // Risk warning alert
    if(m.risk_warning || m.risk_reason){
      appendDetailAlert(body, 'warn', '风险提醒：' + (m.risk_reason || '该 Mod 声明了敏感分类或高危能力，请注意账号与数据安全。'));
    }

    // Classification (actual vs declared)
    var dispCode = m.type || 'VIS';
    var dispZh = m.type_label || dispCode;
    var declCode = m.declared_type || dispCode;
    var declZh = m.declared_type_label || declCode;
    var catText = dispZh + ' (' + dispCode + ')';
    if(declCode && declCode !== dispCode){
      catText += '\n← 清单声明为 ' + declZh + ' (' + declCode + ')，因高危修改已自动升级';
    }

    // Runtime kind & manifest metadata
    var runtimeKind = m.is_native ? '原生 + Lua / 原生二进制' : 'Lua 脚本';
    if(m.native_active) runtimeKind += '（原生实例运行中）';
    var metaLine = runtimeKind + ' · 清单 v' + (m.manifest_version || 1)
      + ' · API ' + (m.loader_api || '默认兼容 (v1)')
      + ' · 优先级 ' + (m.priority || 0);

    // Sandbox policy & server mode
    var sbLine = m.sandbox_enforced
      ? '强制离线沙盒（禁止向官方服上传成绩与游玩记录）'
      : '标准模式（不干扰官方服游玩记录）';
    if(typeof m.sandbox_declared === 'boolean'){
      sbLine += m.sandbox_declared ? ' [清单声明：沙盒]' : ' [清单声明：标准]';
    }
    sbLine += '\n当前服务器：' + (m.server_is_official ? '官方服（严格零污染隔离）' : '社区服 / 离线环境');

    // Status
    var statusText = m.state_tag || (m.incompatible_api ? 'API 不兼容'
      : (m.awaiting_consent ? '待授权'
      : (m.quarantined ? '已隔离'
      : (m.requires_restart ? '需重启生效' : (m.enabled ? '已启用' : '已禁用')))));

    // Permissions & pending high-risk consent
    var pendingLabels = (m.pending_permission_labels && m.pending_permission_labels.length)
      ? m.pending_permission_labels : (m.pending_permissions || []);
    var permText;
    if(pendingLabels.length){
      permText = '以下高危权限尚未授权，启用前需确认：\n• ' + pendingLabels.join('\n• ');
    } else if(m.permissions && m.permissions.length){
      permText = m.permissions.join(', ');
    } else if(m.high_risk_capabilities && m.high_risk_capabilities > 0){
      permText = '已通过所有请求的高危权限授权检查。';
    } else {
      permText = '无特殊权限';
    }

    appendDetailRow(body, '功能分类', catText);
    appendDetailRow(body, '运行形态', metaLine);
    appendDetailRow(body, '作者', m.author || '未知');
    appendDetailRow(body, '沙箱策略', sbLine);
    appendDetailRow(body, '当前状态', statusText);
    appendDetailRow(body, '权限授权', permText);

    // Protected core IPC debugging status & pairing token
    if(m.protected && !m.virtual_extension){
      var ipc = appState.ipc || {};
      if(ipc.running){
        var ipcSummary = '本地端口 127.0.0.1:' + (ipc.port || 0)
          + ' · 开发模式：' + (ipc.developer_mode ? '已开启' : '已关闭');
        appendDetailRow(body, 'IPC 调试', ipcSummary, ipc.token ? ('配对令牌：' + ipc.token) : '');
      } else {
        appendDetailRow(body, 'IPC 调试', 'IPC 调试服务当前未启动（可在任意 Lua Mod 详情中开启）');
      }
    }

    appendDetailRow(body, '简介', m.description || '无描述');

    var foot = document.getElementById('dFoot');
    foot.innerHTML = '';
    var ipcInfo = appState.ipc || {};

    if(m.protected && !m.virtual_extension && ipcInfo.running && ipcInfo.owner_mod_id === 'ark.mod_manager'){
      var stopDbg = document.createElement('button');
      stopDbg.className = 'btn btn-secondary';
      stopDbg.textContent = '停止调试';
      stopDbg.onclick = function(){
        stopDbg.disabled = true;
        invoke('ipc_stop_debug', {}).then(function(res){
          if(res && res.message) setStatus(res.message);
          return refreshState();
        }).catch(function(e){ setStatus(String(e && e.message || e)); }).then(function(){ stopDbg.disabled = false; });
      };
      foot.appendChild(stopDbg);
    }

    if(!m.protected && !m.virtual_extension && !m.is_native && ipcInfo.can_start){
      var startDbg = document.createElement('button');
      startDbg.className = 'btn btn-secondary';
      startDbg.textContent = '开始调试';
      startDbg.onclick = function(){
        startDbg.disabled = true;
        invoke('ipc_start_debug', { id: m.id }).then(function(res){
          if(res && res.message) setStatus(res.message);
          return refreshState();
        }).catch(function(e){ setStatus(String(e && e.message || e)); }).then(function(){ startDbg.disabled = false; });
      };
      foot.appendChild(startDbg);
    }

    if(!m.protected && !m.virtual_extension){
      foot.appendChild(createToggleButton(m));
    }

    if(m.has_config){
      var cfgBtn = document.createElement('button');
      cfgBtn.className = 'btn btn-primary';
      cfgBtn.textContent = '打开配置';
      cfgBtn.onclick = function(){
        closeDetail();
        invoke('open_config', { id: m.id, name: m.name || m.id }).catch(function(e){ setStatus(String(e && e.message || e)); });
      };
      foot.appendChild(cfgBtn);
    }
    if(!m.protected && !m.virtual_extension){
      var delBtn = document.createElement('button');
      delBtn.className = 'btn btn-danger';
      delBtn.textContent = '卸载 Mod';
      delBtn.onclick = function(){
        if(!delBtn.dataset.armed){
          delBtn.dataset.armed = '1';
          delBtn.textContent = '再次点击确认卸载';
          return;
        }
        invoke('uninstall_mod', { id: m.id }).then(function(res){
          closeDetail();
          setStatus((res && res.message) || '已卸载');
          refreshState();
        }).catch(function(e){ setStatus(String(e && e.message || e)); });
      };
      foot.appendChild(delBtn);
    }
    document.getElementById('detailDrawer').style.display = 'flex';
  }

  function closeDetail(){
    detailModId = null;
    document.getElementById('detailDrawer').style.display = 'none';
  }

  function render(){
    document.getElementById('brandTitle').textContent = 'ArkModLoader ' + (appState.version || '');
    if(appState.server_tag || appState.mode_tag){
      document.getElementById('brandSub').textContent = [appState.server_tag, appState.mode_tag].filter(Boolean).join(' · ');
    }
    document.getElementById('safeBanner').style.display = appState.safe_mode ? 'block' : 'none';
    var exitSafeBtn = document.getElementById('tbExitSafe');
    exitSafeBtn.style.display = appState.safe_mode ? 'inline-block' : 'none';
    exitSafeBtn.textContent = appState.safe_mode_exit_scheduled ? '待重启退出安全模式' : '退出安全模式';

    if(appState.status_text){
      setStatus(appState.status_text);
    } else if(appState.ipc && appState.ipc.running && appState.ipc.token_short){
      setStatus('IPC :' + (appState.ipc.port || 0) + ' | 令牌: ' + appState.ipc.token_short + ' | 开发模式: ' + (appState.ipc.developer_mode ? '开' : '关'));
    }

    var tools = document.getElementById('toolActions');
    tools.innerHTML = '';
    (appState.tools || []).forEach(function(tool){
      var card = document.createElement('section');
      card.className = 'tool-card';
      var title = document.createElement('h3');
      title.textContent = tool.title;
      var description = document.createElement('p');
      description.textContent = tool.description;
      var button = document.createElement('button');
      button.className = 'btn btn-' + (tool.style || 'secondary');
      button.textContent = tool.button;
      button.onclick = function(){
        button.disabled = true;
        invoke('run_tool', {id: tool.id}).then(function(res){
          if(res && res.message) setStatus(res.message);
          return refreshState();
        }).catch(function(e){ setStatus(String(e && e.message || e)); }).then(function(){ button.disabled = false; });
      };
      card.appendChild(title); card.appendChild(description); card.appendChild(button);
      tools.appendChild(card);
    });
    var mods = appState.mods || [];
    var enabledCount = mods.filter(function(m){ return m.enabled; }).length;
    document.getElementById('statsText').textContent = '共 ' + mods.length + ' 项 · 已启用 ' + enabledCount;

    var q = searchText.trim().toLowerCase();
    var filtered = mods.filter(function(m){
      if(filterMode === 'enabled' && !m.enabled) return false;
      if(filterMode === 'disabled' && m.enabled) return false;
      if(filterMode === 'extension' && !m.virtual_extension && !m.protected) return false;
      if(!q) return true;
      return (m.name||'').toLowerCase().indexOf(q) >= 0
          || (m.id||'').toLowerCase().indexOf(q) >= 0
          || (m.author||'').toLowerCase().indexOf(q) >= 0;
    });

    var grid = document.getElementById('modList');
    grid.innerHTML = '';
    if(!filtered.length){
      var empty = document.createElement('div');
      empty.className = 'empty';
      empty.textContent = q ? '没有匹配的 Mod' : '暂无匹配项 · 可点击右上角「导入 Mod」选择 ZIP 导入';
      grid.appendChild(empty);
    } else {
      filtered.forEach(function(m){
        var card = document.createElement('div');
        var cardTone = (m.incompatible_api || m.quarantined) ? 'is-err'
          : ((m.awaiting_consent || m.requires_restart) ? 'is-warn'
          : ((m.protected || m.virtual_extension) ? 'is-core'
          : (m.enabled ? 'is-on' : 'is-off')));
        card.className = 'mod-card ' + cardTone;

        var head = document.createElement('div');
        head.className = 'mod-head';
        var titles = document.createElement('div');
        var name = document.createElement('div');
        name.className = 'mod-name';
        name.textContent = m.name || m.id;
        var idEl = document.createElement('div');
        idEl.className = 'mod-id';
        idEl.textContent = m.id + ' · v' + (m.version || '0.0.0');
        titles.appendChild(name); titles.appendChild(idEl);

        var badges = document.createElement('div');
        badges.className = 'badges';
        var bType = document.createElement('span');
        bType.className = 'badge b-type';
        bType.textContent = m.type || 'VIS';
        badges.appendChild(bType);

        if(m.sandbox_enforced){
          var bSb = document.createElement('span');
          bSb.className = 'badge b-warn';
          bSb.textContent = '沙盒';
          badges.appendChild(bSb);
        }

        var bSt = document.createElement('span');
        var stCls = m.incompatible_api || m.quarantined ? 'b-err'
          : (m.awaiting_consent || m.requires_restart ? 'b-warn' : (m.enabled ? 'b-on' : 'b-off'));
        var stTxt = m.incompatible_api ? '不兼容'
          : (m.quarantined ? '隔离'
          : (m.awaiting_consent ? '待授权'
          : (m.requires_restart ? '需重启' : (m.enabled ? '启用' : '禁用'))));
        bSt.className = 'badge ' + stCls;
        bSt.textContent = stTxt;
        badges.appendChild(bSt);
        head.appendChild(titles); head.appendChild(badges);
        card.appendChild(head);

        var desc = document.createElement('div');
        desc.className = 'mod-desc';
        desc.textContent = m.last_error && (m.quarantined || m.incompatible_api)
          ? ('异常: ' + m.last_error)
          : (m.description || '');
        card.appendChild(desc);

        var acts = document.createElement('div');
        acts.className = 'mod-actions';
        if(!m.protected && !m.virtual_extension){
          acts.appendChild(createToggleButton(m));
        }
        if(m.has_config){
          var cfg = document.createElement('button');
          cfg.className = 'btn btn-primary';
          cfg.textContent = '配置';
          cfg.onclick = function(){
            invoke('open_config', { id: m.id, name: m.name || m.id }).catch(function(e){ setStatus(String(e && e.message || e)); });
          };
          acts.appendChild(cfg);
        }
        var det = document.createElement('button');
        det.className = 'btn btn-ghost';
        det.textContent = '详情';
        det.onclick = function(){ openDetail(m); };
        acts.appendChild(det);

        card.appendChild(acts);
        grid.appendChild(card);
      });
    }

    if(detailModId){
      var fresh = null;
      for(var i = 0; i < mods.length; i++){
        if(mods[i].id === detailModId){ fresh = mods[i]; break; }
      }
      if(fresh) openDetail(fresh);
      else closeDetail();
    }
  }

  document.getElementById('navMods').onclick = function(){ switchView('mods'); };
  document.getElementById('navToolbox').onclick = function(){ switchView('toolbox'); };
  document.getElementById('btnClose').onclick = function(){ if(window.arkWeb) window.arkWeb.close('user_close'); };
  document.getElementById('dClose').onclick = closeDetail;
  document.getElementById('searchInput').oninput = function(e){ searchText = e.target.value || ''; render(); };
  document.querySelectorAll('.chip').forEach(function(ch){
    ch.onclick = function(){
      filterMode = ch.getAttribute('data-filter') || 'all';
      document.querySelectorAll('.chip').forEach(function(x){ x.classList.toggle('active', x === ch); });
      render();
    };
  });

  function runAction(method, busyText){
    setStatus(busyText);
    invoke(method, {}).then(function(res){
      setStatus((res && res.message) || '完成');
      refreshState();
    }).catch(function(e){ setStatus(String(e && e.message || e)); });
  }
  document.getElementById('btnImportMod').onclick = function(){ runAction('import_mod', '正在打开 Mod 导入...'); };
  document.getElementById('btnReloadAll').onclick = function(){ runAction('reload_all', '正在热重载...'); };
  document.getElementById('tbReload').onclick = function(){ runAction('reload_all', '正在热重载...'); };
  document.getElementById('tbExitSafe').onclick = function(){ runAction('exit_safe_mode', '正在退出安全模式...'); };
  document.getElementById('tbSwitchCocos').onclick = function(){
    invoke('switch_to_cocos', {}).catch(function(e){ setStatus(String(e && e.message || e)); });
  };

  var booted = false;
  function boot(){
    if(booted || !window.arkWeb) return;
    booted = true;
    if(window.arkWeb.initialData){ appState = window.arkWeb.initialData; render(); }
    else { refreshState(); }
    window.arkWeb.on('ark:back', function(){
      if(detailModId) closeDetail();
      else window.arkWeb.close('back_pressed');
    });
    window.arkWeb.on('manager:refresh', refreshState);
    window.arkWeb.ready();
  }
  if(window.arkWeb) boot();
  else window.addEventListener('arkWebReady', boot);
})();
