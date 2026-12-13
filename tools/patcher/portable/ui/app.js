"use strict";

const $ = (id) => document.getElementById(id);
const settings = () => Object.fromEntries([...document.querySelectorAll("[data-setting]")].map(el => [el.id, el.value]));
const filename = path => path.split(/[\\/]/).at(-1);
const originalIcon = $("app-preview").src;
const extensionCatalog = {
  updater: { label: "社区自更新", desc: "游戏内检查并导出新版安装包", core: true },
  diagnostics: { label: "崩溃诊断", desc: "收集崩溃日志与诊断快照", core: true },
  modes: { label: "扩展玩法", desc: "自定义玩法修改器与判定模式", core: false },
  replay: { label: "回放与幽灵", desc: "录制、回放与幽灵对比", core: false },
  live_art: { label: "动态立绘", desc: "搭档动画与实时立绘渲染", core: false },
  partners: { label: "自定义搭档", desc: "导入自定义搭档与立绘", core: false },
  story: { label: "剧情与 VN", desc: "视觉小说与自定义剧情", core: false },
  world: { label: "离线世界模式", desc: "本地爬梯与世界地图", core: false },
};
let api, busy = false, input = null, profiles = [], localExtensions = [], noticeTimer;

function extensionMeta(name) {
  const key = name.match(/^libark_(.+)_ext\.(so|dylib)$/)?.[1];
  const entry = key ? extensionCatalog[key] : null;
  return {
    key: key || "",
    label: entry?.label || name,
    desc: entry?.desc || name,
    core: Boolean(entry?.core),
  };
}

function createExtensionCard(inputName, value, displayName, checked = true) {
  const meta = extensionMeta(displayName);
  const checkbox = Object.assign(document.createElement("input"), {
    type: "checkbox",
    name: inputName,
    value,
    checked,
  });
  checkbox.dataset.extKey = meta.key;
  const textWrap = document.createElement("span");
  textWrap.className = "ext-meta";
  const title = document.createElement("strong");
  title.textContent = meta.label;
  const sub = document.createElement("code");
  sub.textContent = displayName;
  textWrap.append(title, sub);
  const label = Object.assign(document.createElement("label"), {
    className: "check ext-card",
    title: `${meta.desc}\n${displayName}`,
  });
  label.append(checkbox, textWrap);
  return label;
}

function updateExtensionCount() {
  const boxes = [...document.querySelectorAll("[name=remote_extension]")];
  const checked = boxes.filter(el => el.checked).length;
  $("remote-ext-bar").hidden = !boxes.length;
  $("remote-ext-count").textContent = boxes.length ? `已选 ${checked} / ${boxes.length}` : "";
}

function updateLocalExtensionSummary() {
  const boxes = [...document.querySelectorAll("[name=local_extension]")];
  const checked = boxes.filter(el => el.checked).length;
  $("local-extensions").hidden = !boxes.length;
  $("local-extension-names").textContent = boxes.length ? `已勾选 ${checked} / ${boxes.length} 个本地扩展` : "";
}

function status(text, state = "") {
  $("status-text").textContent = text;
  $("status-dot").className = `status-dot ${state}`;
}

function notice(title, text) {
  clearTimeout(noticeTimer);
  $("notice-title").textContent = title;
  $("notice-body").textContent = text;
  $("notice").hidden = false;
  noticeTimer = setTimeout(() => { $("notice").hidden = true; }, 9000);
}

function page(name) {
  document.querySelectorAll(".page").forEach(panel => { panel.hidden = panel.id !== name; });
  document.querySelectorAll(".nav-item[data-page]").forEach(button => {
    if (button.dataset.page === name) button.setAttribute("aria-current", "page");
    else button.removeAttribute("aria-current");
  });
  $("workspace").scrollTop = 0;
  $("build-button").hidden = name !== "inject";
}

function controls() {
  document.querySelectorAll("button[data-pick], button[data-action]").forEach(button => {
    if (!["show-log", "close-log", "dismiss"].includes(button.dataset.action)) button.disabled = !api || busy;
  });
  $("build-button").disabled = !api || busy || !input;
}

async function job(label, operation, done = "就绪") {
  if (!api || busy) return;
  busy = true;
  controls();
  status(label, "busy");
  try {
    const result = await operation();
    status(done);
    return result;
  } catch (error) {
    status("操作失败", "error");
    notice("操作失败", error.message || String(error));
  } finally {
    busy = false;
    controls();
  }
}

function showProfileWarning() {
  const selected = profiles.find(entry => entry.path === $("profile").value);
  $("profile-warning").textContent = selected?.risk || (input && !selected ? "可在偏移档案页同步、导入或生成。" : "");
}

function renderProfiles(list, selected) {
  profiles = list;
  const tbody = $("profile-rows");
  const select = $("profile");
  const previous = select.value;
  tbody.replaceChildren();
  select.replaceChildren();
  for (const profile of list) {
    const row = tbody.insertRow();
    if (profile.match) row.className = "matched";
    for (const value of [`${profile.version} · ${profile.name}`, profile.platform, profile.build, profile.source]) row.insertCell().textContent = value;
    if (profile.match) select.add(new Option(`${profile.version} · ${profile.source} · ${profile.name}`, profile.path));
  }
  if (!select.options.length) select.add(new Option("当前版本暂无匹配档案", ""));
  else if ([...select.options].some(option => option.value === (selected || previous))) select.value = selected || previous;
  showProfileWarning();
}

function renderRelease(release) {
  $("release-form").hidden = !release;
  $("remote_loader").replaceChildren();
  $("remote_dex").replaceChildren();
  $("remote-extensions").replaceChildren();
  $("remote-ext-bar").hidden = true;
  if (!release) {
    $("release-status").textContent = "导入本地 Release 压缩包/目录，或从 GitHub Release 同步当前平台的加载器和扩展。";
    return;
  }
  const extensions = release.components.filter(item => item.role === "extension");
  const sourceLabel = release.verified ? "已验证发布者签名" : (release.source_label || "发布资源");
  $("release-status").textContent = `${release.tag} · ${sourceLabel} · 共 ${extensions.length} 个扩展`;
  const dexes = release.components.filter(item => item.role === "dex");
  $("release-dex").hidden = !dexes.length;
  if (dexes.length) {
    $("remote_dex").add(new Option("自动选择", "auto"));
    $("remote_dex").add(new Option("使用本机 DEX 或编译", ""));
    for (const {name} of dexes) $("remote_dex").add(new Option(name, name));
  }
  for (const {name, role} of release.components) {
    if (role === "loader") $("remote_loader").add(new Option(name, name));
    if (role !== "extension") continue;
    $("remote-extensions").append(createExtensionCard("remote_extension", name, name, true));
  }
  $("remote_loader").add(new Option("使用本机默认加载器", ""));
  updateExtensionCount();
}

function renderLocalExtensions() {
  const container = $("local-extensions");
  const prevState = new Map([...document.querySelectorAll("[name=local_extension]")].map(el => [el.value, el.checked]));
  container.replaceChildren();
  for (const path of localExtensions) {
    const checked = prevState.has(path) ? prevState.get(path) : true;
    container.append(createExtensionCard("local_extension", path, filename(path), checked));
  }
  updateLocalExtensionSummary();
}

function clearExtensions() {
  localExtensions = [];
  renderLocalExtensions();
}

function renderInput(next) {
  if (input?.platform !== next.platform) {
    renderRelease(null); clearExtensions(); $("loader").value = ""; $("dex").value = "";
  }
  input = next;
  const ios = next.platform === "ios";
  $("platform").hidden = false;
  $("platform").textContent = ios ? "iOS · ARM64" : "Android · ARM64";
  $("empty-source").hidden = true;
  $("selected-source").hidden = false;
  $("profile-selection").hidden = false;
  $("source-name").textContent = next.name;
  $("source-name").title = next.path;
  $("source-version").textContent = [next.package, next.version_name, next.version_code].filter(Boolean).join(" · ");
  $("source-build").textContent = `${ios ? "UUID" : "Build ID"}  ${next.build_id}`;
  $("output").value = next.output;
  $("analysis").textContent = "";
  $("output-note").textContent = ios ? "产出未签名 IPA，供侧载工具签名。" : "Android 输出将使用当前的密钥库签名。";
  document.querySelectorAll("[data-android]").forEach(node => { node.hidden = ios; });
  document.querySelectorAll("[data-ios]").forEach(node => { node.hidden = !ios; });
  renderProfiles(next.profiles);
  controls();
}

async function choosePackage() {
  const [path] = await api.pick("package");
  if (!path) return;
  const next = await job("正在识别安装包…", () => api.inspect(path, $("profiles_directory").value), "安装包已识别");
  if (!next) return;
  renderInput(next);
  if ($("release_repository").value.trim() && $("release-form").hidden) await pull();
}

async function pull() {
  if (!input) { notice("选择安装包", "先打开 APK 或 IPA，再同步对应平台的组件。"); return; }
  if (!$("release_repository").value.trim()) {
    page("settings"); $("release_repository").focus(); notice("配置 Release", "填写 GitHub 仓库后即可同步。"); return;
  }
  const release = await job("正在下载 Release 组件…", () => api.pull_release(settings()), "发布组件已就绪");
  if (release) {
    renderRelease(release);
    if (release.manifest && !$("updater_manifest").value.trim()) $("updater_manifest").value = release.manifest;
  }
}

async function importReleaseZip() {
  if (!input) { notice("选择安装包", "先打开 APK 或 IPA，再导入对应平台的发布压缩包。"); return; }
  const [path] = await api.pick("release_zip");
  if (!path) return;
  const release = await job("正在导入本地发布压缩包…", () => api.import_release_archive(path, settings()), "本地发布组件已就绪");
  if (release) renderRelease(release);
}

async function importReleaseDir() {
  if (!input) { notice("选择安装包", "先打开 APK 或 IPA，再导入对应平台的发布目录。"); return; }
  const [path] = await api.pick("package", "folder");
  if (!path) return;
  const release = await job("正在导入本地发布目录…", () => api.import_release_directory(path, settings()), "本地发布组件已就绪");
  if (release) renderRelease(release);
}

function form() {
  const values = Object.fromEntries([...document.querySelectorAll("[name]:not([name=remote_extension]):not([name=local_extension])")].map(el => [el.name, el.type === "checkbox" ? el.checked : el.value]));
  values.local_extensions = [...document.querySelectorAll("[name=local_extension]:checked")].map(el => el.value);
  values.remote_extensions = [...document.querySelectorAll("[name=remote_extension]:checked")].map(el => el.value);
  return values;
}

async function iconPreview() {
  const path = $("app_icon").value;
  const preview = $("app-preview");
  const enabled = document.querySelector("[name=default_icon]").checked;
  $("icon-filename").textContent = path ? filename(path) : "";
  preview.src = path ? await api.preview_icon(path) : originalIcon;
  preview.hidden = !enabled && !path;
}

async function pickFor(button) {
  const target = $(button.dataset.pick);
  const kind = button.dataset.kind || (target.id === "loader" ? input?.platform === "ios" ? "dylib" : "so" : "package");
  const [path] = await api.pick(kind, button.dataset.mode || "open", target.value);
  if (!path) return;
  target.value = path;
  if (target.id === "app_icon") {
    try { await iconPreview(); }
    catch (error) { target.value = ""; await iconPreview(); throw error; }
  }
}

async function refreshLog() {
  if (!api || !$("log-dialog").open) return;
  const pre = $("log-content");
  const atEnd = pre.scrollHeight - pre.clientHeight - pre.scrollTop < 24;
  pre.textContent = await api.read_log();
  if (atEnd) pre.scrollTop = pre.scrollHeight;
}

const actions = {
  "choose-package": choosePackage,
  pull,
  "import-release-zip": importReleaseZip,
  "import-release-dir": importReleaseDir,
  "ext-select-all"() {
    document.querySelectorAll("[name=remote_extension]").forEach(el => { el.checked = true; });
    updateExtensionCount();
  },
  "ext-select-core"() {
    document.querySelectorAll("[name=remote_extension]").forEach(el => {
      el.checked = Boolean(extensionCatalog[el.dataset.extKey]?.core);
    });
    updateExtensionCount();
  },
  "ext-select-none"() {
    document.querySelectorAll("[name=remote_extension]").forEach(el => { el.checked = false; });
    updateExtensionCount();
  },
  async build() {
    const path = await job("正在生成安装包…", () => api.patch(form(), settings()));
    if (path) { status(`已生成 ${filename(path)}`); notice(input.platform === "ios" ? "已生成未签名 IPA" : "已签名并验证 APK", path); }
  },
  async output() {
    if (!input) return choosePackage();
    const [path] = await api.pick(input.platform === "ios" ? "ipa" : "apk", "save", $("output").value || input.output);
    if (path) $("output").value = path;
  },
  async "local-extensions"() {
    const files = await api.pick(input?.platform === "ios" ? "dylib" : "so", "many");
    if (files.length) {
      const merged = new Set([...localExtensions, ...files]);
      localExtensions = [...merged];
      renderLocalExtensions();
    }
  },
  "clear-extensions": clearExtensions,
  async "clear-icon"() { $("app_icon").value = ""; document.querySelector("[name=default_icon]").checked = true; await iconPreview(); },
  async "sync-profiles"() {
    if (!$("profile_index_url").value.trim()) { page("settings"); $("profile_index_url").focus(); return; }
    const result = await job("正在同步档案…", () => api.sync_profiles(settings()));
    if (result) { renderProfiles(result.profiles); status(`已同步 ${result.count} 份档案`); }
  },
  async "import-profile"() {
    const [path] = await api.pick("profile");
    if (!path) return;
    const result = await job("正在导入档案…", () => api.import_profile(path, $("profiles_directory").value), "档案已导入");
    if (result) renderProfiles(result.profiles, result.selected);
  },
  async generate() {
    if (!input) { notice("选择安装包", "先在 AML 注入页打开 APK 或 IPA。"); return; }
    const result = await job("正在分析游戏二进制…", () => api.generate($("base-profile").value, $("base-binary").value, $("profiles_directory").value));
    if (result) { renderProfiles(result.profiles, result.selected); $("analysis").textContent = result.summary; status("已生成并选中档案"); }
  },
  async "import-key"() {
    const [path] = await api.pick("key");
    if (!path) return;
    const values = await api.read_key(path);
    $("updater_public_key").value = values.key;
    if (values.manifest) $("updater_manifest").value = values.manifest;
    renderRelease(null); status("已导入发布者公钥");
  },
  async "import-signature"() {
    const [path] = await api.pick("signature");
    if (path) { $("signature-name").textContent = await api.read_signature(path); renderRelease(null); status("已导入清单签名"); }
  },
  async "clear-signature"() {
    await api.read_signature(""); $("signature-name").textContent = "随 Release 获取清单签名";
    renderRelease(null); status("已选择云端签名");
  },
  async "export-updater"() {
    const [path] = await api.pick("config", "save", "client-config.json");
    if (path) { await api.export_updater(path, settings(), form().update_export); status("已导出公开更新配置"); }
  },
  async "sign-update"() {
    const [source] = await api.pick("apk");
    if (!source) return;
    const [output] = await api.pick("apk", "save", source.replace(/\.apk$/i, "-signed.apk"));
    if (!output) return;
    const result = await job("正在签名更新 APK…", () => api.sign(source, output, form(), settings()));
    if (result) { status("APK 签名验证通过"); notice("已签名 APK", result); }
  },
  async "save-settings"() { renderProfiles(await api.save_settings(settings())); status("配置已保存"); },
  async "check-tools"() {
    const result = await job("正在检查工具链…", () => api.check_tools(settings()), "工具链检查完成");
    if (result) { $("tool-results").hidden = false; $("tool-results").textContent = result; }
  },
  "open-data": () => api.reveal("data"),
  "open-profiles": () => api.reveal("profiles"),
  "open-report": () => api.reveal("report"),
  dismiss: () => { $("notice").hidden = true; },
  "show-log": () => { $("log-dialog").showModal(); return refreshLog(); },
  "close-log": () => $("log-dialog").close(),
};

document.addEventListener("click", async event => {
  const button = event.target.closest("button");
  if (!button) return;
  event.preventDefault();
  try {
    if (button.dataset.page) { page(button.dataset.page); return; }
    if (button.dataset.action === "dismiss") { actions.dismiss(); return; }
    if (!api) return;
    if (button.dataset.pick) await pickFor(button);
    else if (actions[button.dataset.action]) await actions[button.dataset.action]();
  } catch (error) { status("操作失败", "error"); notice("操作失败", error.message || String(error)); }
});

$("profile").addEventListener("change", showProfileWarning);
$("package_mode").addEventListener("change", () => { $("custom-id").hidden = $("package_mode").value !== "custom"; });
document.querySelector("[name=default_icon]").addEventListener("change", iconPreview);
$("remote-extensions").addEventListener("change", updateExtensionCount);
$("local-extensions").addEventListener("change", updateLocalExtensionSummary);
for (const event of ["dragover", "drop"]) document.addEventListener(event, e => e.preventDefault());

async function boot() {
  if (api) return;
  api = window.pywebview?.api;
  if (!api) return;
  try {
    const config = await api.load_settings();
    for (const [name, value] of Object.entries(config.settings)) if ($(name)) $(name).value = value;
    renderProfiles(await api.list_profiles($("profiles_directory").value));
    status("就绪");
    if (config.error) notice("配置", config.error);
  } catch (error) { notice("启动失败", error.message || String(error)); }
  controls();
}

window.addEventListener("pywebviewready", boot);
controls();
boot();
setInterval(refreshLog, 1000);
