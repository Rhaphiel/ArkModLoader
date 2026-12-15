(function () {
  var logBox = document.getElementById('logBox');
  var greetingEl = document.getElementById('greeting');
  var noteInput = document.getElementById('noteInput');
  var counterBadge = document.getElementById('counterBadge');

  function appendLog(line) {
    var ts = new Date().toLocaleTimeString();
    logBox.textContent = '[' + ts + '] ' + line + '\n' + logBox.textContent;
  }

  function applyState(st) {
    if (!st || typeof st !== 'object') return;
    if (typeof st.theme === 'number') {
      document.body.setAttribute('data-theme', String(st.theme));
    }
    if (typeof st.greeting === 'string') {
      greetingEl.textContent = st.greeting;
      noteInput.value = st.greeting;
    }
    if (typeof st.counter === 'number') {
      counterBadge.textContent = '计数: ' + st.counter;
    }
  }

  document.getElementById('btnClose').onclick = function () {
    if (window.arkWeb) window.arkWeb.close('user_close');
  };

  document.getElementById('btnSave').onclick = function () {
    if (!window.arkWeb) return;
    window.arkWeb.invoke('save_greeting', { text: noteInput.value })
      .then(function (res) {
        applyState(res);
        appendLog('已保存标语: ' + (res && res.greeting || noteInput.value));
      })
      .catch(function (err) { appendLog('保存失败: ' + err); });
  };

  document.getElementById('btnPing').onclick = function () {
    if (!window.arkWeb) return;
    window.arkWeb.emit('ping', { ts: Date.now() });
    appendLog('emit -> ping');
  };

  document.getElementById('btnSettings').onclick = function () {
    if (!window.arkWeb) return;
    window.arkWeb.invoke('open_settings', {})
      .then(function () { appendLog('已打开内置 WebView 配置页'); })
      .catch(function (err) { appendLog('打开配置失败: ' + err); });
  };

  document.getElementById('btnScene').onclick = function () {
    if (!window.arkWeb) return;
    window.arkWeb.invoke('open_hybrid_scene', {})
      .catch(function (err) { appendLog('打开混合场景失败: ' + err); });
  };

  if (window.arkWeb) {
    applyState(window.arkWeb.initialData);
    window.arkWeb.on('host:ready_ack', function (p) {
      applyState(p);
      appendLog('Lua ACK: ' + JSON.stringify(p));
    });
    window.arkWeb.on('pong', function (p) {
      applyState(p);
      appendLog('Lua pong: ' + JSON.stringify(p));
    });
    window.arkWeb.on('settings:updated', function (p) {
      applyState(p);
      appendLog('配置已实时同步: ' + JSON.stringify(p));
    });
    window.arkWeb.on('ark:back', function () {
      window.arkWeb.close('back_pressed');
    });
    window.arkWeb.ready();
  }
})();
