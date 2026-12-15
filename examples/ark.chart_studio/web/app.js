(function () {
  'use strict';

  var DIFF_NAMES = ['PST', 'PRS', 'FTR', 'BYD', 'ETR'];
  var SIDE_LABELS = ['Light', 'Conflict', 'Colorless', 'Lephon', 'Konzetsu'];
  var SECTIONS = ['all', 'custom', 'arcaea', 'mainstory', 'mainstory2', 'sidestory', 'collab', 'variety', 'hidden'];
  var EDIT_SECTIONS = ['custom', 'arcaea', 'mainstory', 'mainstory2', 'sidestory', 'collab', 'variety'];
  var SORT_KEYS = ['title', 'rating', 'bpm', 'score', 'artist', 'date'];
  var MODIFIER_I18N = {
    sudden_plus:   { zh: '上隐 (Sudden+)',     en: 'Sudden+',       descZh: '遮挡轨道上方区域，仅在临近判定线时显示音符', descEn: 'Hide upper lane until notes approach the judgement line' },
    hidden_plus:   { zh: '下隐 (Hidden+)',     en: 'Hidden+',       descZh: '音符接近判定线前淡出隐藏',                   descEn: 'Fade notes out before reaching the judgement line' },
    mirror:        { zh: '左右镜像 (Mirror)',  en: 'Mirror',        descZh: '将全部地面键与音弧水平镜像翻转',             descEn: 'Horizontally mirror all ground notes and arcs' },
    sky_flip:      { zh: '天地翻转 (Sky Flip)', en: 'Sky Flip',     descZh: '交换天键与地键空间分布',                     descEn: 'Invert vertical sky/floor note layout' },
    random:        { zh: '随机轨 (Random)',    en: 'Random',        descZh: '整首曲目随机重排 4 条地面轨道映射',          descEn: 'Randomly permute the 4 ground lanes for the chart' },
    s_random:      { zh: '逐键随机 (S-Random)', en: 'S-Random',     descZh: '每个单键独立随机分配至不同轨道',             descEn: 'Randomize each ground tap independently per note' },
    autoplay:      { zh: '自动演示 (Autoplay)', en: 'Autoplay',     descZh: '自动完美击打全部音符（不计入成绩）',         descEn: 'Automatically hit every note perfectly (unranked)' },
    strict_timing: { zh: '严格判定 (Strict)',  en: 'Strict Timing', descZh: '收紧 PURE/FAR 判定窗口以挑战高精度',        descEn: 'Tighten PURE/FAR judgement windows for accuracy practice' }
  };
  var RATING_PRESETS = [
    { min: 0, max: 20, zh: '全定级', en: 'All Lv' },
    { min: 1, max: 7, zh: 'Lv 1–7', en: 'Lv 1–7' },
    { min: 8, max: 9, zh: 'Lv 8–9+', en: 'Lv 8–9+' },
    { min: 10, max: 10, zh: 'Lv 10+', en: 'Lv 10+' },
    { min: 11, max: 20, zh: 'Lv 11+', en: 'Lv 11+' }
  ];

  var I18N = {
    zh: {
      backToPacks: '曲包',
      backMainMenu: '返回主菜单',
      import: '导入',
      vanilla: '原版选曲',
      manageVisibility: '官方包管理',
      newPack: '+ 新建曲包',
      shuffle: '随机',
      lockedTag: '未下载',
      lockedUnlockTag: '未解锁',
      lockedPlay: '未下载 · 前往原版选曲',
      lockedUnlockPlay: '未解锁 · 前往原版解锁',
      modConfig: 'Mod 配置',
      modifiers: '玩法',
      dockLabel: '快捷拓展',
      dockCustomize: '自定义',
      dockCustomizeTitle: '自定义快捷拓展栏',
      dockCustomizeSub: '默认保留玩法与回放，可自行添加任意 Mod 配置入口并起别名',
      sectionMgrTitle: '管理顶部分类标签',
      sectionMgrSub: '新增自定义分类、修改标签名、隐藏或调整顺序（不影响原版选曲）',
      sectionMgrBtn: '管理标签',
      sectionAddPlaceholder: '输入新分类标签名称...',
      sectionAddBtn: '+ 新增',
      packReorderAction: '拖动排序',
      topbarTitle: '顶栏与界面栏位',
      topbarSub: '自由开关顶部与底部的各项快捷入口，即时生效',
      sfxVolume: '音效音量',
      sfxVolumeSub: '实时调节界面按键与转场合成音效音量',
      moreActions: '更多',
      packActions: '曲包操作',
      packMenuSub: '长按任意曲包可快速打开此菜单',
      packDragTip: '按住拖动可调整曲包顺序',
      replaceCover: '更换封面',
      deletePackConfirmTitle: '确认删除曲包',
      deletePackMove: '删除曲包（曲目迁至默认包）',
      deletePackAll: '级联删除曲包与全部曲目',
      tabSongs: '曲目列表',
      tabDetail: '曲目舞台',
      searchPlaceholder: '搜索曲名 / 曲师 / 谱师...',
      allSongs: '全部曲目',
      allSongsSub: '浏览全曲库',
      customSongs: '自制谱',
      customSongsSub: '已导入自制曲目',
      favorites: '星标收藏',
      favoritesSub: '常玩曲目收藏夹',
      searchResults: '搜索',
      sec_all: '全部',
      sec_custom: '自制',
      sec_arcaea: 'Arcaea',
      sec_mainstory: '主线',
      sec_mainstory2: '主线 II',
      sec_sidestory: '支线',
      sec_collab: '联动',
      sec_variety: '精选',
      sec_hidden: '已隐藏',
      sort_title: '曲名',
      sort_rating: '定级',
      sort_bpm: 'BPM',
      sort_score: '成绩',
      sort_artist: '曲师',
      sort_date: '日期',
      sideAll: '全侧',
      songsUnit: '首',
      packsUnit: '曲包',
      customTag: '自制',
      hiddenTag: '隐藏',
      play: 'START',
      replay: '回放',
      preview: '试听',
      pausePreview: '暂停',
      mute: '静音',
      muted: '已静音',
      noScore: 'NO RECORD',
      edit: '编辑',
      move: '移动',
      del: '删除',
      confirmDel: '确认删除',
      hidePack: '隐藏曲包',
      showPack: '恢复显示',
      editPack: '编辑曲包',
      chartDesigner: '谱师',
      jacketDesigner: '画师',
      notes: '物量',
      duration: '时长',
      avgNps: '均速',
      peakNps: '峰值',
      tap: '地键',
      hold: '长条',
      arc: '音弧',
      arctap: '天键',
      noAffTip: '本地未缓存该难度 .aff 谱面，可在原版选曲下载或导入自制谱后查看详细统计。',
      selectSongTitle: '选择一首曲目',
      selectSongDesc: '在右侧轨条选择曲目以预览曲绘、试听与谱面统计。',
      noMatchSongs: '暂无匹配曲目',
      noMatchSongsDesc: '调整关键词或点击顶部筛选 pill 重置。',
      noPacks: '该分区暂无曲包',
      save: '保存',
      cancel: '取消',
      undo: '撤销',
      importTitle: '导入自制谱',
      importSub: '支持多曲包 ZIP / ARCPKG、多层目录与残缺 songlist 自动修复',
      pickZip: '选择压缩包',
      pickZipDesc: 'ZIP / ARCPKG',
      pickDir: '选择文件夹',
      pickDirDesc: '自动识别多层曲包',
      scanDropzone: '扫描暂存区',
      dropzoneEmpty: '暂存目录为空',
      dropzonePending: '项待导入',
      incompleteTitle: '待补全曲目',
      noIncomplete: '没有待补全的残缺谱面',
      completeImport: '补全并导入',
      discard: '移除',
      toolsTitle: '拓展与设置',
      toolsSub: '快速配置已安装拓展、Mod 选项与界面偏好',
      tabSettings: 'Mod 设置',
      tabModes: '玩法',
      tabPartners: '搭档',
      tabReplay: '回放',
      tabWorld: '世界 / 剧情',
      tabStatus: '状态与界面',
      visibilityTitle: '官方曲包管理',
      visibilitySub: '隐藏后会同步在原版选包中隐藏，不影响成绩与解锁',
      restoreAll: '全部恢复显示'
    },
    en: {
      backToPacks: 'PACKS',
      backMainMenu: 'Main Menu',
      import: 'Import',
      vanilla: 'Vanilla',
      manageVisibility: 'Official Packs',
      newPack: '+ New Pack',
      shuffle: 'Shuffle',
      lockedTag: 'DLC',
      lockedUnlockTag: 'Locked',
      lockedPlay: 'Not Downloaded · Vanilla',
      lockedUnlockPlay: 'Locked · Unlock in Vanilla',
      modConfig: 'Mod Config',
      modifiers: 'Gameplay',
      dockLabel: 'Quick Dock',
      dockCustomize: 'Edit',
      dockCustomizeTitle: 'Customize Quick Dock',
      dockCustomizeSub: 'Keep Gameplay & Replay or pin any Mod config page with custom aliases',
      sectionMgrTitle: 'Manage Section Tabs',
      sectionMgrSub: 'Add custom tabs, rename labels, hide or reorder (zero vanilla impact)',
      sectionMgrBtn: 'Manage',
      sectionAddPlaceholder: 'New section tab name...',
      sectionAddBtn: '+ Add',
      packReorderAction: 'Drag to Reorder',
      topbarTitle: 'HUD & Interface Bars',
      topbarSub: 'Toggle top bar controls and quick strips on or off instantly',
      sfxVolume: 'SFX Volume',
      sfxVolumeSub: 'Adjust UI click and transition synth sound volume in real time',
      moreActions: 'More',
      packActions: 'Pack Actions',
      packMenuSub: 'Long-press any pack plate to open this menu',
      packDragTip: 'Hold & drag to reorder packs',
      replaceCover: 'Change Cover',
      deletePackConfirmTitle: 'Confirm Delete Pack',
      deletePackMove: 'Delete Pack (Move Songs)',
      deletePackAll: 'Delete Pack + All Songs',
      tabSongs: 'Tracks',
      tabDetail: 'Stage',
      searchPlaceholder: 'Search title / artist / charter...',
      allSongs: 'All Tracks',
      allSongsSub: 'Full music library',
      customSongs: 'Custom',
      customSongsSub: 'Imported custom charts',
      favorites: 'Favorites',
      favoritesSub: 'Starred tracks',
      searchResults: 'Search',
      sec_all: 'All',
      sec_custom: 'Custom',
      sec_arcaea: 'Arcaea',
      sec_mainstory: 'Main',
      sec_mainstory2: 'Main II',
      sec_sidestory: 'Side',
      sec_collab: 'Collab',
      sec_variety: 'Misc',
      sec_hidden: 'Hidden',
      sort_title: 'Title',
      sort_rating: 'Level',
      sort_bpm: 'BPM',
      sort_score: 'Score',
      sort_artist: 'Artist',
      sort_date: 'Date',
      sideAll: 'All Sides',
      songsUnit: 'tracks',
      packsUnit: 'packs',
      customTag: 'CUSTOM',
      hiddenTag: 'HIDDEN',
      play: 'START',
      replay: 'Replay',
      preview: 'Preview',
      pausePreview: 'Pause',
      mute: 'Mute',
      muted: 'Muted',
      noScore: 'NO RECORD',
      edit: 'Edit',
      move: 'Move',
      del: 'Delete',
      confirmDel: 'Confirm',
      hidePack: 'Hide Pack',
      showPack: 'Unhide',
      editPack: 'Edit Pack',
      chartDesigner: 'Chart',
      jacketDesigner: 'Art',
      notes: 'Notes',
      duration: 'Time',
      avgNps: 'Avg',
      peakNps: 'Peak',
      tap: 'Tap',
      hold: 'Hold',
      arc: 'Arc',
      arctap: 'ArcTap',
      noAffTip: 'Chart file not cached locally. Download in Vanilla SongSelect or import custom charts.',
      selectSongTitle: 'Select a Track',
      selectSongDesc: 'Choose any track on the right rail to inspect jacket art and chart stats.',
      noMatchSongs: 'No Matching Tracks',
      noMatchSongsDesc: 'Adjust your search or tap the filter pills above.',
      noPacks: 'No packs in this section',
      save: 'Save',
      cancel: 'Cancel',
      undo: 'Undo',
      importTitle: 'Import Charts',
      importSub: 'ZIP / ARCPKG, nested multi-pack folders, and automatic songlist repair',
      pickZip: 'Archive',
      pickZipDesc: 'ZIP / ARCPKG',
      pickDir: 'Folder',
      pickDirDesc: 'Auto-scan nested packs',
      scanDropzone: 'Dropzone',
      dropzoneEmpty: 'Empty dropzone',
      dropzonePending: 'pending',
      incompleteTitle: 'Incomplete Drafts',
      noIncomplete: 'No incomplete drafts waiting',
      completeImport: 'Complete & Import',
      discard: 'Discard',
      toolsTitle: 'Tools & Extensions',
      toolsSub: 'Configure installed extensions, mods, and interface preferences',
      tabSettings: 'Mod Settings',
      tabModes: 'Gameplay',
      tabPartners: 'Partners',
      tabReplay: 'Replays',
      tabWorld: 'World / Story',
      tabStatus: 'Status & UI',
      visibilityTitle: 'Official Pack Visibility',
      visibilitySub: 'Syncs with Vanilla PackSelect without affecting scores or unlocks',
      restoreAll: 'Restore All'
    }
  };

  var snap = null;
  var activeDetail = null;
  var currentView = 'packs';
  var currentSubtab = 'songs';
  var activeSection = 'all';
  var activePackId = '__all__';
  var preferredDiff = 2;
  var searchQuery = '';
  var sortKey = 'title';
  var sortAsc = true;
  var sideFilter = -1;
  var ratingPresetIdx = 0;
  var currentLang = 'zh';
  var currentTheme = 'light';
  var webSfxMode = 'auto'; // 'auto' | 'crystal' | 'off'
  var webSfxVolume = 75;   // 0..100 adjustable volume
  var sectionTabsConfig = null; // null => default SECTIONS
  var DEFAULT_TOPBAR_PREFS = {
    section_tabs: true,
    quick_strip: true,
    search: true,
    import_btn: true,
    theme_btn: true,
    lang_btn: true,
    vanilla_btn: true,
    song_filters: true,
    pack_mod_dock: true,
    song_mod_dock: true
  };
  var topbarPrefs = Object.assign({}, DEFAULT_TOPBAR_PREFS);
  var dockShortcuts = null; // null => default [Gameplay, Replay]
  var activePackPopover = null;
  var audioState = { is_playing: false, playing_song_id: '', muted: false, progress: 0, position_ms: 0, start_ms: 0, end_ms: 0 };
  var activeSheet = null;
  var pendingPreviewPlanId = null;
  var toastTimer = null;
  var prefSyncTimer = null;
  var detailSeq = 0;
  var songRenderSeq = 0;
  var songRenderRaf = 0;
  var deferredSelectTimer = null;
  var introDone = false;
  var entryCoverDone = false;
  var entryDataDone = false;
  var pendingInitialSnap = null;
  var nativeRevealed = false;
  var entryCurtainStarted = false;
  var entryRevealFallbackTimer = null;
  var hostMode = 'main_menu_overlay';
  var isTransitionExiting = false;
  var staggerPacksNext = false;
  var staggerTracksNext = false;
  var lastRenderedHeroKey = '';
  var previewAudioTimer = null;
  var audioCtx = null;
  var audioMaster = null;
  var launchingGameplay = false;
  var initialViewApplied = false;
  var LOCK_SVG = '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2" stroke-linecap="round" stroke-linejoin="round"><rect x="4" y="11" width="16" height="10" rx="2"/><path d="M8 11V7a4 4 0 018 0v4"/></svg>';

  var $ = function (id) { return document.getElementById(id); };

  function asArray(v) {
    return Array.isArray(v) ? v : [];
  }

  function getSideLabel(side) {
    var n = Number(side);
    if (!isNaN(n) && n >= 0 && n < SIDE_LABELS.length) return SIDE_LABELS[n];
    if (!isNaN(n) && n >= 0) return 'Side ' + n;
    return 'Unknown';
  }

  function getSideEdgeClass(side) {
    var n = Number(side);
    if (!isNaN(n) && n >= 0 && n <= 4) return 'side-' + n;
    return 'side-unknown';
  }

  function isInsDiff(d) {
    if (!d) return false;
    var rc = (d.rating_class != null) ? Number(d.rating_class) : Number(d.rc);
    if (rc !== 3) return false;
    return Number(d.rating_class_alias || d.alias || 0) === 1 || d.name === 'INS';
  }

  function getDiffName(rc, diffObj) {
    if (Number(rc) === 3 && isInsDiff(diffObj)) return 'INS';
    if (diffObj && typeof diffObj.name === 'string' && diffObj.name) return diffObj.name;
    return DIFF_NAMES[Number(rc)] || String(rc);
  }

  function getSongDiffPb(s, rc) {
    if (!s) return null;
    if (s.pb_by_diff && typeof s.pb_by_diff === 'object') {
      var byRc = s.pb_by_diff[String(rc)];
      if (byRc && byRc.score > 0) return byRc;
    }
    if (s.pb && Number(s.best_diff) === Number(rc)) return s.pb;
    return null;
  }

  function lookupModifierI18n(m) {
    var raw = String((m && m.id) || '').toLowerCase();
    var bare = raw.indexOf('ark:') === 0 ? raw.slice(4) : raw;
    if (bare === 'random_lanes') bare = 'random';
    return MODIFIER_I18N[raw] || MODIFIER_I18N[bare] || null;
  }

  function getModifierLabel(m) {
    var info = lookupModifierI18n(m);
    if (info) return currentLang === 'en' ? info.en : info.zh;
    return (m && m.name) || (m && m.id) || '';
  }

  function getModifierDesc(m) {
    var info = lookupModifierI18n(m);
    if (info) return currentLang === 'en' ? info.descEn : info.descZh;
    return (m && m.description) || '';
  }

  function getDefaultSectionTabs() {
    return SECTIONS.map(function (id) {
      return { id: id, label: '', custom: false, hidden: false };
    });
  }

  function getEffectiveSectionTabs() {
    var raw = Array.isArray(sectionTabsConfig) && sectionTabsConfig.length
      ? sectionTabsConfig
      : getDefaultSectionTabs();
    var out = [];
    var seen = {};
    raw.forEach(function (item) {
      if (!item || typeof item !== 'object' || !item.id) return;
      var id = String(item.id);
      if (seen[id]) return;
      seen[id] = true;
      var isBuiltin = SECTIONS.indexOf(id) >= 0;
      out.push({
        id: id,
        label: typeof item.label === 'string' ? item.label : '',
        custom: !isBuiltin,
        hidden: (id === 'all') ? false : !!item.hidden
      });
    });
    // Ensure every built-in section exists in the config list so users can always unhide them
    SECTIONS.forEach(function (id) {
      if (!seen[id]) {
        seen[id] = true;
        out.push({ id: id, label: '', custom: false, hidden: false });
      }
    });
    return out;
  }

  function getSectionTabDisplayName(tab) {
    if (!tab) return '';
    if (tab.label && tab.label.trim()) return tab.label.trim();
    var key = 'sec_' + tab.id;
    var loc = t(key);
    return loc === key ? tab.id : loc;
  }

  function getPackSectionLabel(secId) {
    var id = String(secId || 'arcaea');
    var tabs = getEffectiveSectionTabs();
    for (var i = 0; i < tabs.length; i++) {
      if (tabs[i].id === id) return getSectionTabDisplayName(tabs[i]);
    }
    var key = 'sec_' + id;
    var loc = t(key);
    return loc === key ? id : loc;
  }

  function getEditablePackSections() {
    var tabs = getEffectiveSectionTabs();
    var out = [];
    var seen = {};
    tabs.forEach(function (tab) {
      if (tab.id === 'all' || tab.id === 'hidden') return;
      if (!seen[tab.id]) {
        seen[tab.id] = true;
        out.push({ id: tab.id, label: getSectionTabDisplayName(tab), custom: !!tab.custom });
      }
    });
    EDIT_SECTIONS.forEach(function (id) {
      if (!seen[id]) {
        seen[id] = true;
        out.push({ id: id, label: getPackSectionLabel(id), custom: false });
      }
    });
    return out;
  }

  function t(key) {
    var dict = I18N[currentLang] || I18N.zh;
    return dict[key] || I18N.zh[key] || key;
  }

  function formatMsClock(ms) {
    var sec = Math.max(0, Math.floor((Number(ms) || 0) / 1000));
    var m = Math.floor(sec / 60);
    var s = sec % 60;
    return (m < 10 ? '0' : '') + m + ':' + (s < 10 ? '0' : '') + s;
  }

  /* ==========================================================================
     Multi-Channel Game SFX (Loud, Smooth Crystalline Web Audio Synth + Native)
     ========================================================================== */
  function ensureAudioCtx() {
    if (audioCtx) {
      if (audioCtx.state === 'suspended' && audioCtx.resume) {
        try { audioCtx.resume(); } catch (e) {}
      }
      return audioCtx;
    }
    var AC = window.AudioContext || window.webkitAudioContext;
    if (!AC) return null;
    try {
      audioCtx = new AC();
      var masterGain = audioCtx.createGain();
      masterGain.gain.value = Math.max(0, Math.min(2.6, (Number(webSfxVolume) || 0) / 100 * 2.30));
      if (audioCtx.createDynamicsCompressor) {
        var comp = audioCtx.createDynamicsCompressor();
        comp.threshold.value = -3;
        comp.knee.value = 6;
        comp.ratio.value = 3;
        comp.attack.value = 0.003;
        comp.release.value = 0.12;
        masterGain.connect(comp);
        comp.connect(audioCtx.destination);
      } else {
        masterGain.connect(audioCtx.destination);
      }
      audioMaster = masterGain;
    } catch (e) {
      audioCtx = null;
      audioMaster = null;
    }
    return audioCtx;
  }

  function playTone(ctx, freq, startOffset, dur, gainPeak, type, endFreq) {
    var now = ctx.currentTime + (startOffset || 0);
    var osc = ctx.createOscillator();
    var g = ctx.createGain();
    osc.type = type || 'sine';
    osc.frequency.setValueAtTime(freq, now);
    if (endFreq) osc.frequency.exponentialRampToValueAtTime(endFreq, now + dur);
    var peak = Math.min(0.95, (Number(gainPeak) || 0.2) * 1.28);
    g.gain.setValueAtTime(0.0001, now);
    g.gain.linearRampToValueAtTime(peak, now + 0.010);
    g.gain.exponentialRampToValueAtTime(0.0001, now + dur);
    osc.connect(g);
    g.connect(audioMaster || ctx.destination);
    osc.start(now);
    osc.stop(now + dur + 0.02);
  }

  function playCrystalSynth(kind, opts) {
    var ctx = ensureAudioCtx();
    if (!ctx) return;
    var k = kind || 'tap';
    if (k === 'pack_open') {
      // Silky ascending crystalline arpeggio (D5 -> A5 -> D6 -> F#6)
      playTone(ctx, 587.33, 0.00, 0.18, 0.24, 'triangle');
      playTone(ctx, 880.00, 0.04, 0.21, 0.22, 'sine');
      playTone(ctx, 1174.66, 0.085, 0.26, 0.20, 'sine');
      playTone(ctx, 1479.98, 0.125, 0.30, 0.14, 'sine');
    } else if (k === 'start') {
      // Majestic crystal chord swell into GameScene
      playTone(ctx, 523.25, 0.00, 0.34, 0.28, 'triangle');
      playTone(ctx, 659.25, 0.035, 0.36, 0.24, 'sine');
      playTone(ctx, 783.99, 0.07, 0.38, 0.24, 'sine');
      playTone(ctx, 1046.50, 0.105, 0.44, 0.22, 'sine');
      playTone(ctx, 1567.98, 0.14, 0.48, 0.15, 'sine');
    } else if (k === 'back') {
      // Gentle warm descending prism chime (smooth, never harsh)
      playTone(ctx, 880.00, 0.00, 0.13, 0.21, 'sine', 659.25);
      playTone(ctx, 587.33, 0.05, 0.18, 0.18, 'triangle', 440.00);
    } else if (k === 'song') {
      // Soft glass marimba tick
      playTone(ctx, 784.0, 0.00, 0.08, 0.20, 'triangle', 1046.5);
      playTone(ctx, 1318.5, 0.025, 0.10, 0.13, 'sine');
    } else if (k === 'diff') {
      var rc = (opts && typeof opts.rc === 'number') ? opts.rc : 2;
      var scale = [659.25, 783.99, 987.77, 1174.66, 1318.51];
      var f = scale[Math.max(0, Math.min(4, rc))] || 987.77;
      playTone(ctx, f, 0.00, 0.13, 0.22, 'triangle');
      playTone(ctx, f * 1.5, 0.028, 0.17, 0.14, 'sine');
    } else if (k === 'fav') {
      var on = !(opts && opts.on === false);
      playTone(ctx, on ? 1046.5 : 880.0, 0.00, 0.13, 0.22, 'sine');
      playTone(ctx, on ? 1567.98 : 659.25, 0.06, 0.19, 0.20, 'sine');
    } else if (k === 'modal') {
      playTone(ctx, 740.0, 0.00, 0.13, 0.18, 'sine', 987.77);
    } else if (k === 'error') {
      playTone(ctx, 320.0, 0.00, 0.11, 0.22, 'triangle', 260.0);
      playTone(ctx, 260.0, 0.085, 0.14, 0.20, 'triangle', 210.0);
    } else {
      playTone(ctx, 987.77, 0.00, 0.075, 0.18, 'sine', 1174.66);
    }
  }

  function applySfxVolumeGain() {
    if (audioMaster && audioCtx) {
      var gainVal = Math.max(0, Math.min(2.6, (Number(webSfxVolume) || 0) / 100 * 2.30));
      try {
        audioMaster.gain.setValueAtTime(gainVal, audioCtx.currentTime);
      } catch (e) {
        audioMaster.gain.value = gainVal;
      }
    }
  }

  function sfx(kind, opts) {
    if (webSfxMode === 'off' || Number(webSfxVolume) <= 0) return;
    var k = kind || 'tap';
    var isPreview = !!(window.arkWeb && window.arkWeb.__previewMode);
    if (webSfxMode === 'crystal' || webSfxMode === 'auto' || isPreview) {
      applySfxVolumeGain();
      playCrystalSynth(k, opts);
    }
    // In 'auto' mode only layer native start SFX on gameplay launch so Pack <-> Song feels musical & cohesive;
    // 'native' mode delegates all clicks to native Arcaea SFX.
    if ((webSfxMode === 'native' || (webSfxMode === 'auto' && k === 'start'))
        && !isPreview && window.arkWeb && window.arkWeb.emit) {
      window.arkWeb.emit('sfx', { kind: k, id: 13, volume: Math.max(0, Math.min(1.5, (Number(webSfxVolume) || 0) / 100)) });
    }
  }

  /* ==========================================================================
     Scene Curtain & View Wipe Choreography (Symmetric Two-Sided Crystal Wings)
     ========================================================================== */
  function finishEntryCurtainIfReady() {
    if (introDone || !entryCoverDone || !entryDataDone) return;
    introDone = true;
    var curtain = $('sceneCurtain');
    if (curtain) curtain.setAttribute('data-state', 'closed');
    // Render the initial snapshot while the crystal wings are 100% SEALED opaque so heavy DOM
    // construction (packs/songs/images) NEVER competes with the closing animation on 2nd+ opens!
    if (pendingInitialSnap) {
      var queuedSnap = pendingInitialSnap;
      pendingInitialSnap = null;
      applySnapshot(queuedSnap, false);
    }
    document.body.classList.remove('curtain-bare');
    var app = $('studioApp');
    if (app) {
      app.classList.add('is-entering');
      setTimeout(function () { app.classList.remove('is-entering'); }, 460);
    }
    if (curtain) {
      // Hold wings sealed opaque briefly after DOM build so Chromium/WKWebView finishes
      // rasterizing and GPU-uploading the new stage before parting the crystal wings smoothly
      // (fixes fast 2nd+ opens on Android where cached snapshots opened before the surface painted).
      setTimeout(function () {
        requestAnimationFrame(function () {
          requestAnimationFrame(function () {
            curtain.setAttribute('data-state', 'open');
          });
        });
      }, 150);
    }
  }

  function startEntryCurtainSweep() {
    if (entryCurtainStarted || introDone) return;
    entryCurtainStarted = true;
    if (entryRevealFallbackTimer) {
      clearTimeout(entryRevealFallbackTimer);
      entryRevealFallbackTimer = null;
    }
    var curtain = $('sceneCurtain');
    if (!curtain) {
      entryCoverDone = true;
      finishEntryCurtainIfReady();
      return;
    }
    // Guarantee Chromium/WKWebView commits a painted `open` start frame BEFORE starting the `closing`
    // transition, and keep `.game-shell` untouched until the wings have completely sealed shut!
    curtain.setAttribute('data-state', 'open');
    void curtain.offsetWidth;
    requestAnimationFrame(function () {
      requestAnimationFrame(function () {
        if (introDone) return;
        curtain.setAttribute('data-state', 'closing');
        var closedSettled = false;
        var startedAt = Date.now();
        var wing = curtain.querySelector('.cw-top');
        var completeClose = function () {
          if (closedSettled) return;
          closedSettled = true;
          if (wing) wing.removeEventListener('transitionend', onWingEnd);
          curtain.setAttribute('data-state', 'closed');
          entryCoverDone = true;
          finishEntryCurtainIfReady();
        };
        var onWingEnd = function (ev) {
          if (ev && ev.propertyName && ev.propertyName !== 'transform') return;
          if (Date.now() - startedAt < 240) return;
          completeClose();
        };
        if (wing) wing.addEventListener('transitionend', onWingEnd);
        setTimeout(completeClose, 340);
      });
    });
  }

  function beginEntryCurtain() {
    var curtain = $('sceneCurtain');
    var isPreview = !!(window.arkWeb && window.arkWeb.__previewMode);
    if (isPreview || !curtain) {
      entryCoverDone = true;
      finishEntryCurtainIfReady();
      return;
    }
    document.body.classList.add('curtain-bare');
    curtain.setAttribute('data-state', 'open');
    if (nativeRevealed) {
      startEntryCurtainSweep();
      return;
    }
    // Safety fallback in case host build does not emit `ark:revealed`
    if (entryRevealFallbackTimer) clearTimeout(entryRevealFallbackTimer);
    entryRevealFallbackTimer = setTimeout(function () {
      entryRevealFallbackTimer = null;
      startEntryCurtainSweep();
    }, 280);
  }

  function playIntroCurtain() {
    entryDataDone = true;
    finishEntryCurtainIfReady();
  }

  // Gameplay Launch Curtain Choreography:
  // 1. Crystal wings glide closed over Chart Studio (220ms) and stay SEALED opaque
  // 2. Host invokes ark.play.launch -> GameLoadingScene loads chart/audio hidden behind our wings
  // 3. When GameScene enters (`ark:gameplay_enter`), Studio DOM hides (`curtain-bare`) and wings
  //    smoothly part open directly into the loaded GameScene before closing the transparent WebView!
  function playLaunchCurtain(sfxKind, onLaunch) {
    if (isTransitionExiting) return;
    isTransitionExiting = true;
    launchingGameplay = true;
    sfx(sfxKind || 'start');
    var curtain = $('sceneCurtain');
    var isPreview = !!(window.arkWeb && window.arkWeb.__previewMode);
    if (curtain) curtain.setAttribute('data-state', 'closing');
    setTimeout(function () {
      var abortOpen = function (err) {
        isTransitionExiting = false;
        launchingGameplay = false;
        document.body.classList.remove('curtain-bare');
        if (curtain) curtain.setAttribute('data-state', 'open');
        if (err) { sfx('error'); showToast(err.message || err); }
      };
      if (typeof onLaunch === 'function') {
        try {
          var p = onLaunch();
          if (p && typeof p.then === 'function') {
            p.then(function () {
              if (isPreview) setTimeout(function () { abortOpen(null); }, 420);
              // On device: keep wings sealed (`closed`) until `ark:gameplay_enter` arrives!
              if (curtain && launchingGameplay) curtain.setAttribute('data-state', 'closed');
            }, abortOpen);
            return;
          }
        } catch (e) {
          abortOpen(e);
          return;
        }
      }
      if (isPreview) setTimeout(function () { abortOpen(null); }, 360);
    }, 220);
  }

  function openCurtainIntoGame() {
    launchingGameplay = false;
    isTransitionExiting = false;
    if (window.arkWeb) window.arkWeb.close('gameplay_entered');
  }

  function abortLaunchCurtain(msg) {
    if (!launchingGameplay) return;
    launchingGameplay = false;
    isTransitionExiting = false;
    document.body.classList.remove('curtain-bare');
    var curtain = $('sceneCurtain');
    if (curtain) curtain.setAttribute('data-state', 'open');
    if (msg) showToast(msg);
  }

  // Symmetric exit back to the live underlying scene (MainMenu / SongSelect):
  // 1. Wings close over Chart Studio (205ms)
  // 2. Prepare host exit (stop preview BGM, restore MainMenu BGM or queue direct native SongSelect)
  // 3. Wings smoothly part open over the live underlying scene (265ms)
  // 4. Close the transparent WebView cleanly with zero black screen or flash
  function playSymmetricExit(sfxKind, exitMode) {
    if (isTransitionExiting) return;
    isTransitionExiting = true;
    var curtain = $('sceneCurtain');
    var isPreview = !!(window.arkWeb && window.arkWeb.__previewMode);

    // Jumping from MainMenu overlay into vanilla SongSelect: do NOT play a double mod curtain!
    // Trigger vanilla SongSelect directly while Studio stays opaque; MainMenuScene::onExit unmounts
    // our WebView cleanly once vanilla's transition takes over (zero MainMenu flash, single transition).
    if (!isPreview && exitMode === 'switch_to_native' && hostMode === 'main_menu_overlay') {
      invoke('prepare_exit', { mode: 'switch_to_native' }).then(function (res) {
        if (!res || res.native_triggered !== true) {
          invoke('finish_exit', { mode: 'switch_to_native' }).catch(function () {
            if (window.arkWeb) window.arkWeb.close('switch_native');
          });
        }
      }, function () {
        invoke('finish_exit', { mode: 'switch_to_native' }).catch(function () {
          if (window.arkWeb) window.arkWeb.close('switch_native');
        });
      });
      return;
    }

    sfx(sfxKind || 'back');
    if (curtain) curtain.setAttribute('data-state', 'closing');
    setTimeout(function () {
      var doneOpen = function () {
        invoke('finish_exit', { mode: exitMode || 'return_parent' }).catch(function () {
          if (window.arkWeb) window.arkWeb.close(exitMode === 'switch_to_native' ? 'switch_native' : 'user_back');
        });
      };
      var revealParent = function () {
        if (isPreview) {
          isTransitionExiting = false;
          if (curtain) curtain.setAttribute('data-state', 'open');
          return;
        }
        document.body.classList.add('curtain-bare');
        requestAnimationFrame(function () {
          requestAnimationFrame(function () {
            if (curtain) curtain.setAttribute('data-state', 'open');
            setTimeout(doneOpen, 270);
          });
        });
      };
      invoke('prepare_exit', { mode: exitMode || 'return_parent' }).then(revealParent, revealParent);
    }, 225);
  }

  function sweepViewWipe(dir) {
    var w = $('viewWipe');
    if (!w) return;
    w.classList.remove('sweep-fwd', 'sweep-back');
    requestAnimationFrame(function () {
      w.classList.add(dir === 'back' ? 'sweep-back' : 'sweep-fwd');
    });
  }

  function animateScoreRoll(el, targetScore, finalText) {
    if (!el || !targetScore || targetScore <= 0) return;
    var start = Math.max(0, targetScore - Math.min(targetScore, 140000));
    var t0 = performance.now ? performance.now() : Date.now();
    var dur = 240;
    function fmt(v) {
      var s = String(Math.floor(v));
      while (s.length < 8) s = '0' + s;
      return s.slice(0, 2) + "'" + s.slice(2, 5) + "'" + s.slice(5, 8);
    }
    function step(now) {
      var p = Math.min(1, ((now || Date.now()) - t0) / dur);
      var eased = 1 - Math.pow(1 - p, 3);
      if (p < 1) {
        el.textContent = fmt(start + (targetScore - start) * eased);
        requestAnimationFrame(step);
      } else {
        el.textContent = finalText;
      }
    }
    requestAnimationFrame(step);
  }

  /* Global Diamond Press Ripple for Tactile Game Feel */
  document.addEventListener('pointerdown', function (e) {
    var target = e.target && e.target.closest ? e.target.closest(
      '.btn-play-wing, .pack-plate, .quick-plate, .track-plate, .diff-plate, .hud-btn, .hud-pill, .hud-back-wing, .hud-icon-btn, .corner-pill, .wave-btn, .launch-sub-btn'
    ) : null;
    if (!target || target.disabled) return;
    var rect = target.getBoundingClientRect();
    var rip = document.createElement('span');
    rip.className = 'crystal-ripple';
    rip.style.left = (e.clientX - rect.left) + 'px';
    rip.style.top = (e.clientY - rect.top) + 'px';
    target.appendChild(rip);
    setTimeout(function () { if (rip.parentNode) rip.parentNode.removeChild(rip); }, 460);
  }, { passive: true });

  /* Sync live audio preview buttons & scrubber in-place without rebuilding entire detail DOM */
  function syncAudioUi() {
    if (!activeDetail) return;
    var playingThis = !!(audioState.is_playing && audioState.playing_song_id === activeDetail.id);
    var playBtn = document.getElementById('btnPreviewToggle');
    if (playBtn) {
      playBtn.classList.toggle('active', playingThis);
      var bars = playBtn.querySelector('.wave-bars');
      if (bars) bars.classList.toggle('playing', playingThis);
      var wlbl = playBtn.querySelector('.wave-label');
      if (wlbl) wlbl.textContent = playingThis ? t('pausePreview') : t('preview');
    }
    var muteBtn = document.getElementById('btnPreviewMute');
    if (muteBtn) {
      muteBtn.classList.toggle('active', !!audioState.muted);
      muteBtn.textContent = audioState.muted ? t('muted') : t('mute');
    }
    var fill = document.getElementById('audioScrubFill');
    var lbl = document.getElementById('audioTimeLabel');
    if (fill) {
      var pct = playingThis ? Math.max(0, Math.min(100, (Number(audioState.progress) || 0) * 100)) : 0;
      fill.style.width = pct.toFixed(1) + '%';
    }
    if (lbl) {
      if (playingThis && audioState.end_ms > audioState.start_ms) {
        lbl.textContent = formatMsClock(audioState.position_ms) + ' / ' + formatMsClock(audioState.end_ms);
      } else {
        lbl.textContent = activeDetail.audio_preview_text || '00:00';
      }
    }
  }

  function updatePreviewAudioSimulator() {
    if (!(window.arkWeb && window.arkWeb.__previewMode)) return;
    clearInterval(previewAudioTimer);
    if (!audioState.is_playing) return;
    previewAudioTimer = setInterval(function () {
      if (!audioState.is_playing) { clearInterval(previewAudioTimer); return; }
      var span = Math.max(12000, (audioState.end_ms || 68000) - (audioState.start_ms || 42000));
      var nextProg = ((Number(audioState.progress) || 0) + (160 / span)) % 1;
      audioState.progress = nextProg;
      audioState.position_ms = Math.floor((audioState.start_ms || 42000) + span * nextProg);
      syncAudioUi();
    }, 160);
  }

  function invoke(method, payload) {
    if (!window.arkWeb) return Promise.reject(new Error('arkWeb unavailable'));
    return window.arkWeb.invoke(method, payload || {});
  }

  function showToast(msg) {
    if (!msg) return;
    var el = $('toast');
    el.textContent = String(msg);
    el.classList.add('show');
    clearTimeout(toastTimer);
    toastTimer = setTimeout(function () { el.classList.remove('show'); }, 2400);
  }

  function setImgWithFallback(img, urls, onSuccess) {
    var list = Array.isArray(urls) && urls.length ? urls : ['art/cover_default.jpg'];
    var idx = 0;
    function next() {
      if (idx >= list.length) return;
      img.src = list[idx++];
    }
    img.onerror = next;
    img.onload = function () { if (onSuccess) onSuccess(img.currentSrc || img.src); };
    next();
  }

  function getCatalogMutationRev() {
    return (snap && snap.stats && snap.stats.mutation != null) ? String(snap.stats.mutation) : '0';
  }

  function getPackCoverUrls(pack) {
    if (pack && Array.isArray(pack.cover_urls) && pack.cover_urls.length) {
      return pack.cover_urls;
    }
    if (!pack || pack.is_virtual || !pack.id) {
      return ['art/cover_default.jpg'];
    }
    var pid = pack.id;
    var rev = getCatalogMutationRev();
    return [
      '../_ark/vfs/songs/pack/1080_select_' + pid + '.png?r=' + rev,
      '../_ark/vfs/songs/pack/1080/select_' + pid + '.png?r=' + rev,
      '../_ark/vfs/songs/pack/select_' + pid + '.png?r=' + rev,
      '../_ark/vfs/img/pack/select_' + pid + '.png?r=' + rev,
      'art/cover_default.jpg'
    ];
  }

  function getSongJacketUrls(song, diff, thumb) {
    if (song && Array.isArray(song.jacket_urls) && song.jacket_urls.length) {
      return song.jacket_urls;
    }
    if (!song || !song.id) {
      return ['art/cover_default.jpg'];
    }
    var sid = song.id;
    var rc = (diff != null) ? Number(diff) : (song.active_diff != null ? Number(song.active_diff) : (song.best_diff != null ? Number(song.best_diff) : 2));
    var rev = getCatalogMutationRev();
    var urls = [];
    var seen = {};
    function addVfs(vpath) {
      if (!vpath || seen[vpath]) return;
      seen[vpath] = true;
      urls.push('../_ark/vfs/' + vpath + '?r=' + rev);
    }
    var diffList = song.difficulties || song.diffs || [];
    var dInfo = null;
    for (var i = 0; i < diffList.length; i++) {
      var item = diffList[i];
      var itemRc = (item.rating_class != null) ? Number(item.rating_class) : Number(item.rc);
      if (itemRc === rc) { dInfo = item; break; }
    }
    var hasOverride = !!(dInfo && dInfo.jacket_override) || (rc === 3);
    if (hasOverride) {
      var ds = String(rc);
      if (thumb) {
        addVfs('songs/' + sid + '/1080_' + ds + '_256.jpg');
        addVfs('songs/' + sid + '/' + ds + '_256.jpg');
        addVfs('songs/dl_' + sid + '/1080_' + ds + '_256.jpg');
      }
      addVfs('songs/' + sid + '/1080_' + ds + '.jpg');
      addVfs('songs/' + sid + '/' + ds + '.jpg');
      addVfs('songs/dl_' + sid + '/1080_' + ds + '.jpg');
    }
    if (thumb) {
      addVfs('songs/' + sid + '/1080_base_256.jpg');
      addVfs('songs/' + sid + '/base_256.jpg');
      addVfs('songs/' + sid + '/base_256.png');
      addVfs('songs/dl_' + sid + '/1080_base_256.jpg');
      addVfs('songs/dl_' + sid + '/base_256.jpg');
    }
    addVfs('songs/' + sid + '/1080_base.jpg');
    addVfs('songs/' + sid + '/base.jpg');
    addVfs('songs/' + sid + '/base.png');
    addVfs('songs/dl_' + sid + '/1080_base.jpg');
    addVfs('songs/dl_' + sid + '/base.jpg');
    urls.push('art/cover_default.jpg');
    return urls;
  }

  function applyI18nStatic() {
    document.documentElement.lang = currentLang === 'en' ? 'en' : 'zh-CN';
    $('btnLang').textContent = currentLang === 'en' ? '中' : 'EN';
    $('searchInput').placeholder = t('searchPlaceholder');
    document.querySelectorAll('[data-i18n]').forEach(function (el) {
      el.textContent = t(el.getAttribute('data-i18n'));
    });
    updateSongFilterPills();
  }

  function applyTheme(themeName) {
    currentTheme = themeName === 'dark' ? 'dark' : 'light';
    document.body.setAttribute('data-theme', currentTheme);
    $('themeIcon').innerHTML = currentTheme === 'dark'
      ? '<circle cx="12" cy="12" r="5"/><path d="M12 1v2M12 21v2M4.22 4.22l1.42 1.42M18.36 18.36l1.42 1.42M1 12h2M21 12h2M4.22 19.78l1.42-1.42M18.36 5.64l1.42-1.42"/>'
      : '<path d="M21 12.8A9 9 0 1111.2 3 7 7 0 0021 12.8z"/>';
  }

  function applyTopbarPrefs() {
    var p = topbarPrefs || DEFAULT_TOPBAR_PREFS;
    var inSongs = currentView === 'songs';
    if ($('sectionFilters')) $('sectionFilters').hidden = inSongs || (p.section_tabs === false);
    if ($('songFilterRibbon')) $('songFilterRibbon').hidden = !inSongs || (p.song_filters === false);
    if ($('quickCollections')) $('quickCollections').hidden = (p.quick_strip === false);
    if ($('hudSearch')) $('hudSearch').hidden = (p.search === false);
    if ($('btnImport')) $('btnImport').hidden = (p.import_btn === false);
    if ($('btnTheme')) $('btnTheme').hidden = (p.theme_btn === false);
    if ($('btnLang')) $('btnLang').hidden = (p.lang_btn === false);
    if ($('btnNative')) $('btnNative').hidden = (p.vanilla_btn === false);
    if ($('packModDock')) $('packModDock').hidden = (p.pack_mod_dock === false);
  }

  function schedulePrefSync() {
    clearTimeout(prefSyncTimer);
    var rp = RATING_PRESETS[ratingPresetIdx] || RATING_PRESETS[0];
    prefSyncTimer = setTimeout(function () {
      invoke('update_ui_prefs', {
        section: activeSection,
        sort_key: sortKey,
        sort_asc: sortAsc,
        side_filter: sideFilter,
        min_rating: rp.min,
        max_rating: rp.max,
        search_query: searchQuery,
        last_pack_id: activePackId,
        last_diff: preferredDiff,
        web_theme: currentTheme,
        web_lang: currentLang,
        web_sfx: webSfxMode,
        web_sfx_volume: Number(webSfxVolume),
        dock_shortcuts: Array.isArray(dockShortcuts) ? dockShortcuts : undefined,
        topbar_prefs: topbarPrefs,
        section_tabs: Array.isArray(sectionTabsConfig) ? sectionTabsConfig : undefined
      }).catch(function () {});
    }, 220);
  }

  function updateSongFilterPills() {
    $('btnSortCycle').textContent = t('sort_' + sortKey);
    $('btnSortDir').textContent = sortAsc ? '↑' : '↓';
    $('btnSideCycle').textContent = sideFilter < 0 ? t('sideAll') : getSideLabel(sideFilter);
    $('btnSideCycle').classList.toggle('active', sideFilter >= 0);
    var rp = RATING_PRESETS[ratingPresetIdx] || RATING_PRESETS[0];
    $('btnRatingCycle').textContent = currentLang === 'en' ? rp.en : rp.zh;
    $('btnRatingCycle').classList.toggle('active', ratingPresetIdx > 0);
  }

  function setView(viewName, animateDir, precomputedSongs) {
    var prevView = currentView;
    currentView = viewName === 'songs' ? 'songs' : 'packs';
    if (prevView !== currentView) {
      if (deferredSelectTimer) {
        clearTimeout(deferredSelectTimer);
        deferredSelectTimer = null;
      }
      if (animateDir) {
        sweepViewWipe(animateDir);
        if (currentView === 'songs') staggerTracksNext = true;
        else staggerPacksNext = true;
      }
      if (currentView !== 'songs') {
        songRenderSeq++;
        if (songRenderRaf) { cancelAnimationFrame(songRenderRaf); songRenderRaf = 0; }
        audioState.is_playing = false;
        audioState.playing_song_id = '';
        updatePreviewAudioSimulator();
        invoke('audio_play_menu_bgm', {}).catch(function () {
          invoke('audio_fade_stop', { duration: 0.24 }).catch(function () {});
        });
      }
    }
    closePackPopover();
    $('stage').setAttribute('data-view', currentView);
    var inSongs = currentView === 'songs';
    $('btnBackPacks').hidden = !inSongs;
    $('brandBlock').hidden = inSongs;
    $('packCrumb').hidden = !inSongs;
    $('bgSongAura').classList.toggle('visible', inSongs && !!activeDetail);
    applyTopbarPrefs();

    if (inSongs) renderSongsView(precomputedSongs);
    else renderPackGallery();
  }

  function setSubtab(tab) {
    currentSubtab = tab === 'detail' ? 'detail' : 'songs';
    $('stage').setAttribute('data-subtab', currentSubtab);
    document.querySelectorAll('#mobileSubtabs .seg-tab').forEach(function (b) {
      b.classList.toggle('active', b.getAttribute('data-subtab') === currentSubtab);
    });
  }

  function getPackById(pid) {
    if (!snap || !snap.packs) return null;
    for (var i = 0; i < snap.packs.length; i++) {
      if (snap.packs[i].id === pid) return snap.packs[i];
    }
    return null;
  }

  function applySnapshot(nextSnap, keepSelection) {
    if (!nextSnap || typeof nextSnap !== 'object') return;
    snap = nextSnap;
    audioState = snap.audio || audioState;

    if (!keepSelection && snap.ui) {
      activeSection = snap.ui.section || 'all';
      sortKey = SORT_KEYS.indexOf(snap.ui.sort_key) >= 0 ? snap.ui.sort_key : 'title';
      sortAsc = snap.ui.sort_asc !== false;
      sideFilter = typeof snap.ui.side_filter === 'number' ? snap.ui.side_filter : -1;
      searchQuery = snap.ui.search_query || '';
      activePackId = snap.ui.last_pack_id || '__all__';
      if (typeof snap.ui.last_diff === 'number' && snap.ui.last_diff >= 0 && snap.ui.last_diff <= 4) {
        preferredDiff = snap.ui.last_diff;
      }
      if (Array.isArray(snap.ui.section_tabs) && snap.ui.section_tabs.length) {
        sectionTabsConfig = snap.ui.section_tabs.map(function (x) { return Object.assign({}, x); });
      } else {
        sectionTabsConfig = null;
      }
      var minR = Number(snap.ui.min_rating) || 0;
      var maxR = Number(snap.ui.max_rating) || 20;
      ratingPresetIdx = 0;
      for (var i = 0; i < RATING_PRESETS.length; i++) {
        if (RATING_PRESETS[i].min === minR && RATING_PRESETS[i].max === maxR) { ratingPresetIdx = i; break; }
      }
      if (snap.ui.web_theme) applyTheme(snap.ui.web_theme);
      if (snap.ui.web_lang === 'en' || snap.ui.web_lang === 'zh') currentLang = snap.ui.web_lang;
      if (snap.ui.web_sfx === 'auto' || snap.ui.web_sfx === 'crystal' || snap.ui.web_sfx === 'native' || snap.ui.web_sfx === 'off') webSfxMode = snap.ui.web_sfx;
      if (typeof snap.ui.web_sfx_volume === 'number' && !isNaN(snap.ui.web_sfx_volume)) {
        webSfxVolume = Math.max(0, Math.min(100, Math.round(snap.ui.web_sfx_volume)));
        applySfxVolumeGain();
      }
      if (Array.isArray(snap.ui.dock_shortcuts)) {
        dockShortcuts = snap.ui.dock_shortcuts.slice();
      } else {
        dockShortcuts = null;
      }
      if (snap.ui.topbar_prefs && typeof snap.ui.topbar_prefs === 'object') {
        topbarPrefs = Object.assign({}, DEFAULT_TOPBAR_PREFS, snap.ui.topbar_prefs);
      } else {
        topbarPrefs = Object.assign({}, DEFAULT_TOPBAR_PREFS);
      }
    }

    if (snap.host_mode) hostMode = snap.host_mode;
    if (snap.selected_detail) activeDetail = snap.selected_detail;
    $('studioApp').classList.toggle('compact', !!(snap.settings && snap.settings.compact_density));
    if ($('searchInput').value !== searchQuery) $('searchInput').value = searchQuery;
    $('searchClear').hidden = !searchQuery;
    if (searchQuery) $('hudSearch').classList.add('open');

    updateHeaderBadges();
    applyI18nStatic();
    applyTopbarPrefs();
    if (!initialViewApplied && snap.initial_view === 'songs') {
      initialViewApplied = true;
      setView('songs');
      if (snap.auto_preview_on_open || (!audioState.is_playing && (!snap.settings || snap.settings.auto_preview_bgm !== false))) {
        var songsNow = getFilteredSongs();
        var targetPost = (activeDetail && songsNow.find(function (s) { return s.id === activeDetail.id; })) || songsNow[0];
        if (targetPost) {
          var targetRc = (activeDetail && typeof activeDetail.active_diff === 'number') ? activeDetail.active_diff : preferredDiff;
          setTimeout(function () {
            if (currentView !== 'songs') return;
            if (!audioState.is_playing) {
              selectSong(targetPost.id, targetRc, true);
            }
          }, 220);
        }
      }
    } else {
      initialViewApplied = true;
      renderPackGallery();
      if (currentView === 'songs') renderSongsView();
    }
    renderDetail(true);
    playIntroCurtain();
  }

  function updateHeaderBadges() {
    if (!snap) return;
    var st = snap.stats || {};
    $('statsSubtitle').textContent = (st.total_packs || 0) + ' ' + t('packsUnit') + ' · ' + (st.total_songs || 0) + ' ' + t('songsUnit');
    var pending = ((snap.dropzone && snap.dropzone.pending_count) || 0) + asArray(snap.incomplete_queue).length;
    var ib = $('importBadge');
    ib.hidden = pending <= 0;
    ib.textContent = String(pending);
    $('toolsWarnDot').hidden = !(asArray(snap.conflicts).length > 0);
    var imp = snap.import_state || {};
    updateImportProgress(imp.busy, imp.progress, imp.status);
  }

  function updateImportProgress(busy, progress, status) {
    var bar = $('importProgressBar');
    bar.hidden = !busy;
    if (busy) {
      $('importProgressFill').style.width = Math.max(4, Math.min(100, Number(progress) || 0)) + '%';
      $('importProgressText').textContent = (status || 'Importing...') + ' (' + Math.round(Number(progress) || 0) + '%)';
    }
  }

  function handleDockItemClick(it) {
    if (!it) return;
    sfx('modal');
    if (it.kind === 'mod_config' && it.mod_id) {
      invoke('open_mod_config', { mod_id: it.mod_id, name: it.title || it.mod_id }).catch(function (e) { showToast(e.message || e); });
      return;
    }
    if (it.modal_kind === 'ext_modes') { openToolsSheet('ext_modes'); return; }
    if (it.modal_kind === 'ext_partners') { openToolsSheet('ext_partners'); return; }
    if (it.modal_kind === 'ext_replay') { openToolsSheet('ext_replay'); return; }
    if (it.modal_kind === 'ext_world') { openToolsSheet('ext_world'); return; }
    if (it.modal_kind === 'ext_diag' || it.modal_kind === 'conflicts') { openToolsSheet('status'); return; }
    if (it.modal_kind === 'mod_settings') { openToolsSheet('settings'); return; }
    invoke('invoke_dock', { id: it.id }).then(function () {
      showToast(it.title);
    }).catch(function (e) { showToast(e.message || e); });
  }

  function getDefaultDockShortcuts() {
    var out = [];
    var ext = (snap && snap.extensions) || {};
    if (!snap || (ext.modes && ext.modes.installed)) {
      out.push({ id: 'builtin.modes', kind: 'ext_modes', alias: '' });
    }
    if (!snap || (ext.replay && ext.replay.installed)) {
      out.push({ id: 'builtin.replay', kind: 'ext_replay', alias: '' });
    }
    return out;
  }

  function getVisibleDockItems() {
    if (!snap || (snap.settings && snap.settings.enable_mod_dock === false)) return [];
    var liveById = {};
    asArray(snap.dock_items).forEach(function (x) { liveById[x.id] = x; });

    var configured = Array.isArray(dockShortcuts) ? dockShortcuts : getDefaultDockShortcuts();
    var out = [];
    configured.forEach(function (sc) {
      if (!sc || typeof sc !== 'object') return;
      if (sc.kind === 'ext_modes' || sc.id === 'builtin.modes') {
        var liveM = liveById['builtin.modes'];
        if (!liveM) return;
        out.push({
          id: 'builtin.modes',
          modal_kind: 'ext_modes',
          title: (sc.alias && sc.alias.trim()) ? sc.alias.trim() : t('modifiers'),
          badge: liveM.badge || '',
          active: !!liveM.active,
          is_external: false
        });
      } else if (sc.kind === 'ext_replay' || sc.id === 'builtin.replay') {
        var liveR = liveById['builtin.replay'];
        if (!liveR) return;
        out.push({
          id: 'builtin.replay',
          modal_kind: 'ext_replay',
          title: (sc.alias && sc.alias.trim()) ? sc.alias.trim() : t('replay'),
          badge: liveR.badge || '',
          active: !!liveR.active,
          is_external: false
        });
      } else if (sc.kind === 'mod_config' && sc.mod_id) {
        out.push({
          id: 'cfg:' + sc.mod_id,
          kind: 'mod_config',
          mod_id: sc.mod_id,
          title: (sc.alias && sc.alias.trim()) ? sc.alias.trim() : (sc.default_name || sc.mod_id),
          badge: '',
          active: false,
          is_external: true
        });
      }
    });

    // Always append any third-party runtime-registered external mod_dock buttons so external mods stay accessible
    asArray(snap.dock_items).forEach(function (it) {
      if (it && it.is_external) out.push(it);
    });
    return out;
  }

  function buildDockChip(it) {
    var b = document.createElement('button');
    b.type = 'button';
    b.className = 'dock-chip' + (it.active ? ' active' : '') + (it.is_external ? ' is-external' : '');
    var label = document.createElement('span');
    label.textContent = it.title;
    b.appendChild(label);
    if (it.badge) {
      var bg = document.createElement('span');
      bg.className = 'dock-badge';
      bg.textContent = String(it.badge);
      b.appendChild(bg);
    }
    b.onclick = function () { handleDockItemClick(it); };
    return b;
  }

  function buildDockConfigureBtn() {
    var b = document.createElement('button');
    b.type = 'button';
    b.className = 'dock-chip-cfg';
    b.title = t('dockCustomizeTitle');
    b.textContent = '+ ' + t('dockCustomize');
    b.onclick = function () { sfx('modal'); openDockConfigSheet(); };
    return b;
  }

  function openDockConfigSheet() {
    openSheet('dock_config', t('dockCustomizeTitle'), t('dockCustomizeSub'));
    var body = $('sheetBody');
    var foot = $('sheetFoot');
    var working = (Array.isArray(dockShortcuts) ? dockShortcuts : getDefaultDockShortcuts()).map(function (x) {
      return Object.assign({}, x);
    });
    var availableMods = [];

    function saveWorking() {
      dockShortcuts = working.slice();
      schedulePrefSync();
      renderPackModDock();
      if (currentView === 'songs') renderDetail();
    }

    function draw() {
      body.innerHTML = '';

      // 1. Built-in quick switches (Gameplay / Replay)
      var hasModes = working.some(function (x) { return x.kind === 'ext_modes' || x.id === 'builtin.modes'; });
      var hasReplay = working.some(function (x) { return x.kind === 'ext_replay' || x.id === 'builtin.replay'; });
      var builtinGrid = document.createElement('div');
      builtinGrid.className = 'switch-grid';
      [
        { key: 'ext_modes', id: 'builtin.modes', on: hasModes, label: t('modifiers') },
        { key: 'ext_replay', id: 'builtin.replay', on: hasReplay, label: t('replay') }
      ].forEach(function (bi) {
        var tile = document.createElement('button');
        tile.type = 'button';
        tile.className = 'toggle-tile' + (bi.on ? ' on' : '');
        tile.innerHTML = '<span></span><span class="pill-switch"></span>';
        tile.querySelector('span:first-child').textContent = bi.label;
        tile.onclick = function () {
          sfx();
          var idx = working.findIndex(function (x) { return x.kind === bi.key || x.id === bi.id; });
          if (idx >= 0) working.splice(idx, 1);
          else working.unshift({ id: bi.id, kind: bi.key, alias: '' });
          saveWorking();
          draw();
        };
        builtinGrid.appendChild(tile);
      });
      body.appendChild(builtinGrid);

      // 2. Current pinned shortcuts with editable alias + reorder/delete
      var pinnedBlock = document.createElement('div');
      pinnedBlock.className = 'card-block';
      pinnedBlock.innerHTML = '<div class="card-block-title">' + (currentLang === 'en' ? 'Pinned Shortcuts & Aliases' : '已固定快捷按键（可自定义别名）') + '</div>';
      if (!working.length) {
        var emp = document.createElement('div');
        emp.style.cssText = 'font-size:12px;color:var(--ink-3);';
        emp.textContent = currentLang === 'en' ? 'No pinned shortcuts yet.' : '当前未固定任何快捷按键。';
        pinnedBlock.appendChild(emp);
      } else {
        working.forEach(function (sc, idx) {
          var row = document.createElement('div');
          row.className = 'item-row';
          var defName = sc.kind === 'ext_modes' ? t('modifiers')
            : (sc.kind === 'ext_replay' ? t('replay') : (sc.default_name || sc.mod_id || sc.id));
          var left = document.createElement('div');
          left.className = 'item-row-info';
          var subTxt = sc.kind === 'mod_config' ? (sc.mod_id || '') : defName;
          left.innerHTML = '<div class="item-row-sub" style="margin-bottom:4px;"></div>';
          left.querySelector('.item-row-sub').textContent = subTxt;
          var aliasInp = document.createElement('input');
          aliasInp.type = 'text';
          aliasInp.value = sc.alias || '';
          aliasInp.placeholder = (currentLang === 'en' ? 'Alias: ' : '别名（默认：') + defName + (currentLang === 'en' ? '' : '）');
          aliasInp.style.cssText = 'width:100%;padding:5px 9px;border-radius:7px;border:1px solid var(--line);background:var(--glass);font-size:12px;';
          aliasInp.oninput = function () {
            sc.alias = aliasInp.value;
            saveWorking();
          };
          left.appendChild(aliasInp);
          row.appendChild(left);

          var acts = document.createElement('div');
          acts.style.cssText = 'display:flex;gap:4px;flex:0 0 auto;';
          if (idx > 0) {
            var up = document.createElement('button');
            up.type = 'button'; up.className = 'btn btn-soft btn-sm'; up.textContent = '↑';
            up.onclick = function () {
              sfx();
              var tmp = working[idx - 1]; working[idx - 1] = working[idx]; working[idx] = tmp;
              saveWorking(); draw();
            };
            acts.appendChild(up);
          }
          var rm = document.createElement('button');
          rm.type = 'button'; rm.className = 'btn btn-soft btn-sm'; rm.textContent = '×';
          rm.onclick = function () {
            sfx('back');
            working.splice(idx, 1);
            saveWorking(); draw();
          };
          acts.appendChild(rm);
          row.appendChild(acts);
          pinnedBlock.appendChild(row);
        });
      }
      body.appendChild(pinnedBlock);

      // 3. Add a Mod Config shortcut
      var addBlock = document.createElement('div');
      addBlock.className = 'card-block';
      addBlock.innerHTML = '<div class="card-block-title">' + (currentLang === 'en' ? 'Pin a Mod Configuration Page' : '添加 Mod 配置界面快捷按键') + '</div>';
      var modsWithCfg = availableMods.filter(function (m) { return m && m.has_cfg; });
      if (!modsWithCfg.length) {
        var note = document.createElement('div');
        note.style.cssText = 'font-size:12px;color:var(--ink-3);';
        note.textContent = currentLang === 'en' ? 'Loading configurable mods...' : '正在读取可配置 Mod 列表...';
        addBlock.appendChild(note);
      } else {
        modsWithCfg.forEach(function (m) {
          var already = working.some(function (x) { return x.kind === 'mod_config' && x.mod_id === m.id; });
          var row = document.createElement('div');
          row.className = 'item-row';
          row.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
          row.querySelector('.item-row-title').textContent = m.name;
          row.querySelector('.item-row-sub').textContent = m.id;
          var btn = document.createElement('button');
          btn.type = 'button';
          btn.className = already ? 'btn btn-soft btn-sm' : 'btn btn-primary btn-sm';
          btn.textContent = already ? (currentLang === 'en' ? 'Pinned' : '已添加') : (currentLang === 'en' ? '+ Pin' : '+ 添加');
          btn.disabled = already;
          btn.onclick = function () {
            sfx('fav', { on: true });
            working.push({ id: 'cfg:' + m.id, kind: 'mod_config', mod_id: m.id, default_name: m.name, alias: '' });
            saveWorking();
            draw();
          };
          row.appendChild(btn);
          addBlock.appendChild(row);
        });
      }
      body.appendChild(addBlock);
    }

    draw();
    invoke('get_mod_settings_list', {}).then(function (res) {
      availableMods = asArray(res && res.mods);
      if (activeSheet === 'dock_config') draw();
    }).catch(function () {});

    var resetBtn = document.createElement('button');
    resetBtn.type = 'button'; resetBtn.className = 'btn btn-soft';
    resetBtn.textContent = currentLang === 'en' ? 'Reset Default' : '恢复默认';
    resetBtn.onclick = function () {
      sfx();
      dockShortcuts = null;
      working = getDefaultDockShortcuts();
      schedulePrefSync();
      renderPackModDock();
      if (currentView === 'songs') renderDetail();
      draw();
    };
    var doneBtn = document.createElement('button');
    doneBtn.type = 'button'; doneBtn.className = 'btn btn-primary';
    doneBtn.textContent = t('save');
    doneBtn.onclick = function () { sfx(); closeSheet(); };
    foot.appendChild(resetBtn);
    foot.appendChild(doneBtn);
  }

  function openSectionTabsManagerSheet() {
    openSheet('section_tabs', t('sectionMgrTitle'), t('sectionMgrSub'));
    var body = $('sheetBody');
    var foot = $('sheetFoot');
    var working = getEffectiveSectionTabs().map(function (x) { return Object.assign({}, x); });

    function commitWorking() {
      sectionTabsConfig = working.map(function (x) {
        return { id: x.id, label: x.label || '', custom: !!x.custom, hidden: !!x.hidden };
      });
      // If currently active section was hidden or deleted, return cleanly to 'all'
      var curTab = working.find(function (x) { return x.id === activeSection && !x.hidden; });
      if (!curTab) activeSection = 'all';
      schedulePrefSync();
      renderPackGallery();
    }

    function draw() {
      body.innerHTML = '';

      // 1. Add Custom Section Tab
      var addCard = document.createElement('div');
      addCard.className = 'card-block';
      addCard.innerHTML =
        '<div class="card-block-title">' + (currentLang === 'en' ? 'Add Custom Section Tab' : '新增自定义分类标签') + '</div>' +
        '<div class="sec-add-bar">' +
          '<input id="newSectionTabName" type="text" maxlength="24">' +
          '<button id="btnAddSectionTab" type="button" class="btn btn-primary btn-sm"></button>' +
        '</div>' +
        '<div style="font-size:11px;color:var(--ink-3);">' +
          (currentLang === 'en'
            ? 'Custom tabs only organize packs inside Chart Studio; vanilla Arcaea packlist stays untouched.'
            : '自定义分类仅在星曜曲库工坊中生效，新建曲包归入此分类时原版选曲完全不受影响。') +
        '</div>';
      var nameInp = addCard.querySelector('#newSectionTabName');
      var addBtn = addCard.querySelector('#btnAddSectionTab');
      nameInp.placeholder = t('sectionAddPlaceholder');
      addBtn.textContent = t('sectionAddBtn');

      var doAdd = function () {
        var label = (nameInp.value || '').trim();
        if (!label) { showToast(currentLang === 'en' ? 'Please enter a tab name' : '请输入分类标签名称'); return; }
        var slug = label.toLowerCase().replace(/[^a-z0-9]+/g, '_').replace(/^_+|_+$/g, '');
        if (!slug) slug = String(Date.now()).slice(-6);
        var candId = 'custom_' + slug;
        var suffix = 2;
        while (working.some(function (x) { return x.id === candId; })) {
          candId = 'custom_' + slug + '_' + (suffix++);
        }
        // Insert right after 'custom' tab for easy discovery
        var insIdx = working.findIndex(function (x) { return x.id === 'custom'; });
        var entry = { id: candId, label: label, custom: true, hidden: false };
        if (insIdx >= 0) working.splice(insIdx + 1, 0, entry);
        else working.push(entry);
        sfx('fav', { on: true });
        commitWorking();
        draw();
      };
      addBtn.onclick = doAdd;
      nameInp.onkeydown = function (e) { if (e.key === 'Enter') doAdd(); };
      body.appendChild(addCard);

      // 2. Existing Tabs (Rename / Hide / Reorder / Delete Custom)
      var listCard = document.createElement('div');
      listCard.className = 'card-block';
      listCard.innerHTML = '<div class="card-block-title">' + (currentLang === 'en' ? 'Tabs Order, Labels & Visibility' : '现有分类标签（可改名、隐藏、排序，新增项可删除）') + '</div>';

      working.forEach(function (tab, idx) {
        var row = document.createElement('div');
        row.className = 'sec-mgr-row' + (tab.hidden ? ' is-hidden-tab' : '');

        var badge = document.createElement('span');
        badge.className = 'sec-mgr-badge' + (tab.custom ? '' : ' builtin');
        badge.textContent = tab.custom ? (currentLang === 'en' ? 'Custom' : '自建') : (currentLang === 'en' ? 'Built-in' : '内置');
        row.appendChild(badge);

        var inp = document.createElement('input');
        inp.type = 'text';
        inp.className = 'sec-mgr-input';
        inp.value = tab.label || '';
        var defaultKey = 'sec_' + tab.id;
        var defaultLoc = t(defaultKey);
        inp.placeholder = defaultLoc === defaultKey ? tab.id : defaultLoc;
        inp.oninput = function () {
          tab.label = inp.value;
          commitWorking();
        };
        row.appendChild(inp);

        var acts = document.createElement('div');
        acts.style.cssText = 'display:flex;gap:4px;flex:0 0 auto;align-items:center;';

        if (idx > 0) {
          var up = document.createElement('button');
          up.type = 'button'; up.className = 'btn btn-soft btn-sm'; up.textContent = '↑';
          up.onclick = function () {
            sfx();
            var tmp = working[idx - 1]; working[idx - 1] = working[idx]; working[idx] = tmp;
            commitWorking(); draw();
          };
          acts.appendChild(up);
        }
        if (idx < working.length - 1) {
          var dn = document.createElement('button');
          dn.type = 'button'; dn.className = 'btn btn-soft btn-sm'; dn.textContent = '↓';
          dn.onclick = function () {
            sfx();
            var tmp = working[idx + 1]; working[idx + 1] = working[idx]; working[idx] = tmp;
            commitWorking(); draw();
          };
          acts.appendChild(dn);
        }

        if (tab.id !== 'all') {
          var vis = document.createElement('button');
          vis.type = 'button';
          vis.className = tab.hidden ? 'btn btn-outline btn-sm' : 'btn btn-soft btn-sm';
          vis.textContent = tab.hidden ? (currentLang === 'en' ? 'Show' : '显示') : (currentLang === 'en' ? 'Hide' : '隐藏');
          vis.onclick = function () {
            sfx();
            tab.hidden = !tab.hidden;
            commitWorking(); draw();
          };
          acts.appendChild(vis);
        }

        if (tab.custom) {
          var del = document.createElement('button');
          del.type = 'button'; del.className = 'btn btn-danger btn-sm'; del.textContent = '×';
          del.title = t('del');
          del.onclick = function () {
            sfx('back');
            working.splice(idx, 1);
            commitWorking(); draw();
          };
          acts.appendChild(del);
        }

        row.appendChild(acts);
        listCard.appendChild(row);
      });
      body.appendChild(listCard);
    }

    draw();

    var resetBtn = document.createElement('button');
    resetBtn.type = 'button'; resetBtn.className = 'btn btn-soft';
    resetBtn.textContent = currentLang === 'en' ? 'Reset Default' : '恢复默认';
    resetBtn.onclick = function () {
      sfx();
      sectionTabsConfig = null;
      working = getDefaultSectionTabs();
      activeSection = 'all';
      schedulePrefSync();
      renderPackGallery();
      draw();
    };
    var doneBtn = document.createElement('button');
    doneBtn.type = 'button'; doneBtn.className = 'btn btn-primary';
    doneBtn.textContent = t('save');
    doneBtn.onclick = function () { sfx(); closeSheet(); };
    foot.appendChild(resetBtn);
    foot.appendChild(doneBtn);
  }

  function renderPackModDock() {
    var wrap = $('packModDock');
    if (!wrap) return;
    wrap.innerHTML = '';
    if (topbarPrefs && topbarPrefs.pack_mod_dock === false) {
      wrap.hidden = true;
      return;
    }
    wrap.hidden = false;
    var items = getVisibleDockItems();
    items.forEach(function (it) {
      wrap.appendChild(buildDockChip(it));
    });
    if (!snap || !snap.settings || snap.settings.enable_mod_dock !== false) {
      wrap.appendChild(buildDockConfigureBtn());
    }
  }

  /* ==========================================================================
     LEVEL 1: Crystalline Pack Gallery & Mobile Home-Screen Floating Popover
     ========================================================================== */
  function closePackPopover() {
    if (!activePackPopover) return;
    if (activePackPopover.backdrop && activePackPopover.backdrop.parentNode) {
      activePackPopover.backdrop.parentNode.removeChild(activePackPopover.backdrop);
    }
    if (activePackPopover.menu && activePackPopover.menu.parentNode) {
      activePackPopover.menu.parentNode.removeChild(activePackPopover.menu);
    }
    if (activePackPopover.plate) {
      activePackPopover.plate.classList.remove('is-drag-armed');
    }
    activePackPopover = null;
  }

  function openPackDeleteConfirmSheet(p) {
    if (!p || !p.is_custom) return;
    openSheet('pack_delete', t('deletePackConfirmTitle'), p.name + ' (' + (p.song_count || 0) + ' ' + t('songsUnit') + ')');
    var body = $('sheetBody');
    var foot = $('sheetFoot');
    var warn = document.createElement('div');
    warn.className = 'imp-banner';
    warn.textContent = currentLang === 'en'
      ? 'Deleting a custom pack cannot be undone easily. Please choose how to handle songs inside this pack:'
      : '删除自制曲包前请二次确认，并选择如何处理该曲包内的曲目：';
    body.appendChild(warn);

    var acts = document.createElement('div');
    acts.className = 'pack-ctx-actions';
    var delMove = document.createElement('button');
    delMove.type = 'button'; delMove.className = 'pack-ctx-btn danger';
    delMove.textContent = t('deletePackMove');
    delMove.onclick = function () {
      sfx();
      invoke('delete_pack', { pack_id: p.id, policy: 'reassign' }).then(function (r) {
        showToast((r && r.message) || t('del')); closeSheet();
        if (r && r.snapshot) applySnapshot(r.snapshot, true);
      }).catch(function (e) { showToast(e.message || e); });
    };
    var delAll = document.createElement('button');
    delAll.type = 'button'; delAll.className = 'pack-ctx-btn danger-armed';
    delAll.textContent = t('deletePackAll');
    delAll.onclick = function () {
      sfx();
      invoke('delete_pack', { pack_id: p.id, policy: 'cascade' }).then(function (r) {
        showToast((r && r.message) || t('del')); closeSheet();
        if (r && r.snapshot) applySnapshot(r.snapshot, true);
      }).catch(function (e) { showToast(e.message || e); });
    };
    acts.appendChild(delMove);
    acts.appendChild(delAll);
    body.appendChild(acts);

    var cancelBtn = document.createElement('button');
    cancelBtn.type = 'button'; cancelBtn.className = 'btn btn-soft';
    cancelBtn.textContent = t('cancel');
    cancelBtn.onclick = function () { sfx('back'); closeSheet(); };
    foot.appendChild(cancelBtn);
  }

  function openPackFloatPopover(p, plateEl) {
    if (!p || p.is_virtual || !plateEl) return;
    closePackPopover();
    plateEl.classList.add('is-drag-armed');

    var backdrop = document.createElement('div');
    backdrop.className = 'pack-float-backdrop';
    backdrop.addEventListener('pointerdown', function (e) {
      e.stopPropagation();
      closePackPopover();
    });

    var menu = document.createElement('div');
    menu.className = 'pack-float-menu';

    var head = document.createElement('div');
    head.className = 'pfm-head';
    head.textContent = p.name;
    menu.appendChild(head);

    function addAction(label, svgHtml, isDanger, onClick) {
      var b = document.createElement('button');
      b.type = 'button';
      b.className = 'pfm-btn' + (isDanger ? ' danger' : '');
      b.innerHTML = svgHtml + '<span></span>';
      b.querySelector('span').textContent = label;
      b.onclick = function (e) {
        e.stopPropagation();
        closePackPopover();
        onClick();
      };
      menu.appendChild(b);
    }

    if (p.is_custom) {
      addAction(t('editPack'),
        '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M12 20h9"/><path d="M16.5 3.5a2.121 2.121 0 113 3L7 19l-4 1 1-4L16.5 3.5z"/></svg>',
        false,
        function () { sfx('modal'); openPackEditorSheet(p, false); }
      );
      addAction(t('replaceCover'),
        '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><rect x="3" y="3" width="18" height="18" rx="2"/><circle cx="8.5" cy="8.5" r="1.5"/><path d="M21 15l-5-5L5 21"/></svg>',
        false,
        function () {
          sfx('modal');
          invoke('patch_pack_cover', { pack_id: p.id }).then(function (r) {
            showToast((r && r.message) || t('save'));
            if (r && r.snapshot) applySnapshot(r.snapshot, true);
          }).catch(function (e) { showToast(e.message || e); });
        }
      );
      addAction(t('del'),
        '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M3 6h18"/><path d="M19 6v14a2 2 0 01-2 2H7a2 2 0 01-2-2V6"/><path d="M8 6V4a2 2 0 012-2h4a2 2 0 012 2v2"/></svg>',
        true,
        function () { sfx('modal'); openPackDeleteConfirmSheet(p); }
      );
    } else {
      addAction(p.is_hidden ? t('showPack') : t('hidePack'),
        '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M17.94 17.94A10.07 10.07 0 0112 20c-7 0-11-8-11-8a18.45 18.45 0 015.06-5.94"/><path d="M1 1l22 22"/></svg>',
        false,
        function () {
          sfx();
          invoke('set_pack_hidden', { pack_id: p.id, hidden: !p.is_hidden }).then(function (r) {
            if (r && r.snapshot) applySnapshot(r.snapshot, true);
            showToast(p.is_hidden ? t('showPack') : t('hidePack'));
          }).catch(function (err) { showToast(err.message || err); });
        }
      );
    }

    var hint = document.createElement('div');
    hint.className = 'pfm-hint';
    hint.textContent = t('packDragTip');
    menu.appendChild(hint);

    document.body.appendChild(backdrop);
    document.body.appendChild(menu);

    // Smart edge-aware side positioning next to the pressed pack plate
    var pr = plateEl.getBoundingClientRect();
    var mr = menu.getBoundingClientRect();
    var vw = window.innerWidth;
    var vh = window.innerHeight;
    var gap = 10;
    var left = pr.right + gap;
    if (left + mr.width > vw - 10) {
      left = pr.left - mr.width - gap;
    }
    if (left < 10) {
      left = Math.max(10, Math.min(vw - mr.width - 10, pr.left + (pr.width - mr.width) * 0.5));
    }
    var top = pr.top + 8;
    if (top + mr.height > vh - 10) {
      top = Math.max(10, vh - mr.height - 10);
    }
    menu.style.left = left.toFixed(0) + 'px';
    menu.style.top = top.toFixed(0) + 'px';

    activePackPopover = { backdrop: backdrop, menu: menu, plate: plateEl };
  }

  function renderPackGallery() {
    if (!snap) return;
    renderPackModDock();
    var packs = snap.packs || [];
    var virtualById = {};
    packs.forEach(function (p) { if (p.is_virtual) virtualById[p.id] = p; });

    // Top Center HUD Section Tabs (editable / customizable — Feature #17)
    var secWrap = $('sectionFilters');
    secWrap.innerHTML = '';
    var effectiveTabs = getEffectiveSectionTabs();
    var visibleTabs = effectiveTabs.filter(function (tab) { return !tab.hidden; });
    if (!visibleTabs.some(function (tab) { return tab.id === activeSection; })) {
      activeSection = 'all';
    }
    visibleTabs.forEach(function (tab) {
      var pill = document.createElement('button');
      pill.type = 'button';
      pill.className = 'hud-pill' + (activeSection === tab.id ? ' active' : '');
      pill.textContent = getSectionTabDisplayName(tab);
      pill.onclick = function () {
        sfx();
        activeSection = tab.id;
        schedulePrefSync();
        renderPackGallery();
      };
      secWrap.appendChild(pill);
    });
    var editSecPill = document.createElement('button');
    editSecPill.type = 'button';
    editSecPill.className = 'hud-pill hud-pill-edit';
    editSecPill.title = t('sectionMgrTitle');
    editSecPill.textContent = '+';
    editSecPill.onclick = function () {
      sfx('modal');
      openSectionTabsManagerSheet();
    };
    secWrap.appendChild(editSecPill);

    // Quick Jump Crystal Strip
    var qWrap = $('quickCollections');
    qWrap.innerHTML = '';
    [
      {
        id: '__all__', cls: 'qd-all', title: t('allSongs'), sub: t('allSongsSub'),
        count: (virtualById['__all__'] && virtualById['__all__'].song_count) || (snap.songs ? snap.songs.length : 0),
        svg: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2"><path d="M9 18V5l12-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="18" cy="16" r="3"/></svg>'
      },
      {
        id: '__custom_all__', cls: 'qd-custom', title: t('customSongs'), sub: t('customSongsSub'),
        count: (virtualById['__custom_all__'] && virtualById['__custom_all__'].song_count) || 0,
        svg: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2"><path d="M12 2l3 7h7l-5.5 4.5L18.5 21 12 16.5 5.5 21l2-7.5L2 9h7l3-7z"/></svg>'
      },
      {
        id: '__favorites__', cls: 'qd-fav', title: t('favorites'), sub: t('favoritesSub'),
        count: (virtualById['__favorites__'] && virtualById['__favorites__'].song_count) || 0,
        svg: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2"><path d="M20.84 4.61a5.5 5.5 0 00-7.78 0L12 5.67l-1.06-1.06a5.5 5.5 0 00-7.78 7.78l1.06 1.06L12 21.23l7.78-7.78 1.06-1.06a5.5 5.5 0 000-7.78z"/></svg>'
      }
    ].forEach(function (q) {
      var b = document.createElement('button');
      b.type = 'button';
      b.className = 'quick-plate';
      b.innerHTML =
        '<div class="qp-diamond ' + q.cls + '">' + q.svg + '</div>' +
        '<div class="qp-info"><div class="qp-title"></div><div class="qp-sub"></div></div>' +
        '<div class="qp-num"></div>';
      b.querySelector('.qp-title').textContent = q.title;
      b.querySelector('.qp-sub').textContent = q.sub;
      b.querySelector('.qp-num').textContent = String(q.count);
      b.onclick = function () { sfx('pack_open'); openPackIntoSongs(q.id); };
      qWrap.appendChild(b);
    });

    // Visual Tall Pack Art Gallery
    var showHidden = !snap.settings || snap.settings.show_hidden_in_studio !== false;
    var filtered = packs.filter(function (p) {
      if (p.is_virtual) return false;
      if (activeSection === 'all') return showHidden || !p.is_hidden;
      if (activeSection === 'custom') return p.is_custom;
      if (activeSection === 'hidden') return p.is_hidden;
      return p.section === activeSection && (showHidden || !p.is_hidden);
    });

    var grid = $('packGrid');
    grid.innerHTML = '';
    if (!filtered.length) {
      var emp = document.createElement('div');
      emp.className = 'empty-box';
      emp.style.gridColumn = '1 / -1';
      emp.innerHTML = '<div class="empty-title"></div>';
      emp.querySelector('.empty-title').textContent = t('noPacks');
      grid.appendChild(emp);
      return;
    }

    var frag = document.createDocumentFragment();
    var doStagger = staggerPacksNext;
    staggerPacksNext = false;
    filtered.forEach(function (p, idx) {
      var plate = document.createElement('div');
      plate.className = 'pack-plate' + (p.is_hidden ? ' is-hidden' : '') + (doStagger && idx < 10 ? ' stagger-in' : '');
      if (doStagger && idx < 10) plate.style.setProperty('--stagger', (idx * 16) + 'ms');

      var img = document.createElement('img');
      img.className = 'pack-plate-art';
      img.draggable = false;
      img.loading = 'lazy';
      img.decoding = 'async';
      img.alt = p.name;
      setImgWithFallback(img, getPackCoverUrls(p));
      plate.appendChild(img);
      plate.addEventListener('dragstart', function (e) { e.preventDefault(); });

      var vig = document.createElement('div');
      vig.className = 'pack-plate-vignette';
      plate.appendChild(vig);

      var fr = document.createElement('div');
      fr.className = 'pack-plate-frame';
      plate.appendChild(fr);

      var badges = document.createElement('div');
      badges.className = 'pack-plate-badges';
      if (p.is_custom) {
        var b1 = document.createElement('span');
        b1.className = 'pp-tag pp-custom';
        b1.textContent = t('customTag');
        badges.appendChild(b1);
      }
      if (p.is_hidden) {
        var b2 = document.createElement('span');
        b2.className = 'pp-tag pp-hidden';
        b2.textContent = t('hiddenTag');
        badges.appendChild(b2);
      }
      plate.appendChild(badges);

      var cap = document.createElement('div');
      cap.className = 'pack-plate-caption';
      cap.innerHTML = '<div class="pack-plate-name"></div><div class="pack-plate-meta"><span></span><span></span></div>';
      cap.querySelector('.pack-plate-name').textContent = p.name;
      cap.querySelector('.pack-plate-meta span:first-child').textContent = getPackSectionLabel(p.section);
      cap.querySelector('.pack-plate-meta span:last-child').textContent = (p.song_count || 0) + ' ' + t('songsUnit');
      plate.appendChild(cap);

      // Mobile Home-Screen Style Interaction (Window-level pointer/touch tracking for reliable Android WebView drag!):
      //   * Short tap                      -> Open pack directly
      //   * Long-press (~280ms)            -> Pop compact floating action bar beside the pack
      //   * Keep holding & move (>10px)    -> Popover closes seamlessly into GPU FLIP drag reorder!
      plate.dataset.packId = p.id;
      var lpTimer = null;
      var lpArmed = false;
      var lpDragging = false;
      var lpConsumedClick = false;
      var lpStartX = 0, lpStartY = 0;
      var lpPointerId = null;
      var dragGhost = null;
      var dragHint = null;
      var dragOffsetX = 0, dragOffsetY = 0;
      var dragOrderChanged = false;
      var scrollWrap = grid.parentNode;
      var swapCooldownUntil = 0;
      var lastSwappedPlate = null;
      var lastSwapPointerX = 0, lastSwapPointerY = 0;
      var cachedSlotRects = [];
      var cachedSlotsScrollTop = 0;

      var clearHoldVisuals = function () {
        if (lpTimer) { clearTimeout(lpTimer); lpTimer = null; }
        plate.classList.remove('long-pressing', 'is-drag-armed', 'is-drag-source');
      };

      var captureUntransformedSlots = function () {
        cachedSlotsScrollTop = scrollWrap ? scrollWrap.scrollTop : 0;
        var out = [];
        var children = grid.children;
        for (var ci = 0; ci < children.length; ci++) {
          var el = children[ci];
          if (!el.classList || !el.classList.contains('pack-plate')) continue;
          var r = el.getBoundingClientRect();
          out.push({
            el: el,
            left: r.left,
            right: r.right,
            top: r.top,
            bottom: r.bottom,
            width: r.width,
            height: r.height
          });
        }
        cachedSlotRects = out;
      };

      var animateFlipSwap = function (targetPlate, cx, cy) {
        if (!targetPlate || targetPlate === plate || targetPlate.parentNode !== grid) return;
        var children = Array.prototype.slice.call(grid.children);
        var beforeRects = new Map();
        children.forEach(function (el) {
          if (el !== plate) {
            if (el._flipTimer) { clearTimeout(el._flipTimer); el._flipTimer = null; }
            beforeRects.set(el, el.getBoundingClientRect());
          }
        });
        var srcIdx = children.indexOf(plate);
        var dstIdx = children.indexOf(targetPlate);
        if (srcIdx < 0 || dstIdx < 0 || srcIdx === dstIdx) return;
        if (srcIdx < dstIdx) {
          grid.insertBefore(plate, targetPlate.nextSibling);
        } else {
          grid.insertBefore(plate, targetPlate);
        }
        dragOrderChanged = true;
        swapCooldownUntil = Date.now() + 270;
        lastSwappedPlate = targetPlate;
        lastSwapPointerX = cx || 0;
        lastSwapPointerY = cy || 0;
        sfx('song');

        // Clear any residual FLIP transforms BEFORE reading destination layout rects so
        // both hit-test slots and FLIP deltas are computed strictly in true grid layout space!
        var nextChildren = Array.prototype.slice.call(grid.children);
        nextChildren.forEach(function (el) {
          if (el !== plate) {
            el.style.transition = 'none';
            el.style.transform = '';
          }
        });
        captureUntransformedSlots();

        // FLIP: invert & play smooth GPU spring animation on every shifted sibling card
        nextChildren.forEach(function (el) {
          if (el === plate) return;
          var prev = beforeRects.get(el);
          if (!prev) return;
          var next = el.getBoundingClientRect();
          var dx = prev.left - next.left;
          var dy = prev.top - next.top;
          if (Math.abs(dx) < 1 && Math.abs(dy) < 1) return;
          el.style.transition = 'none';
          el.style.transform = 'translate3d(' + dx.toFixed(1) + 'px,' + dy.toFixed(1) + 'px,0)';
          requestAnimationFrame(function () {
            el.style.transition = 'transform 0.24s cubic-bezier(0.22, 1, 0.36, 1)';
            el.style.transform = 'translate3d(0,0,0)';
            el._flipTimer = setTimeout(function () {
              el._flipTimer = null;
              el.style.transition = '';
              el.style.transform = '';
            }, 260);
          });
        });
      };

      var findHitPlateAtPoint = function (cx, cy) {
        if (Date.now() < swapCooldownUntil) return null;
        if (!cachedSlotRects.length) captureUntransformedSlots();
        var sdy = (scrollWrap ? scrollWrap.scrollTop : 0) - cachedSlotsScrollTop;
        for (var ci = 0; ci < cachedSlotRects.length; ci++) {
          var s = cachedSlotRects[ci];
          if (!s || s.el === plate || s.el.parentNode !== grid) continue;
          // Use an inner 72% deadzone-inset core on untransformed layout slots so plates NEVER
          // oscillate/ping-pong mid-animation or chatter near card borders!
          var padX = Math.min(24, s.width * 0.14);
          var padY = Math.min(24, s.height * 0.14);
          var top = s.top - sdy;
          var bottom = s.bottom - sdy;
          if (cx >= s.left + padX && cx <= s.right - padX && cy >= top + padY && cy <= bottom - padY) {
            if (s.el === lastSwappedPlate) {
              var moveDist = Math.hypot ? Math.hypot(cx - lastSwapPointerX, cy - lastSwapPointerY)
                : Math.sqrt(Math.pow(cx - lastSwapPointerX, 2) + Math.pow(cy - lastSwapPointerY, 2));
              if (moveDist < 18) return null;
            }
            return s.el;
          }
        }
        return null;
      };

      var startPackDrag = function (cx, cy) {
        lpDragging = true;
        lpConsumedClick = true;
        dragOrderChanged = false;
        swapCooldownUntil = 0;
        lastSwappedPlate = null;
        captureUntransformedSlots();
        var rect = plate.getBoundingClientRect();
        dragOffsetX = cx - rect.left;
        dragOffsetY = cy - rect.top;

        dragGhost = plate.cloneNode(true);
        dragGhost.className = 'pack-plate pack-drag-ghost' + (p.is_hidden ? ' is-hidden' : '');
        dragGhost.style.width = rect.width + 'px';
        dragGhost.style.height = rect.height + 'px';
        dragGhost.style.left = '0px';
        dragGhost.style.top = '0px';
        dragGhost.style.transform = 'translate3d(' + rect.left.toFixed(1) + 'px,' + rect.top.toFixed(1) + 'px,0) scale(1.06) rotate(-1.4deg)';
        document.body.appendChild(dragGhost);

        dragHint = document.createElement('div');
        dragHint.className = 'pack-drag-hint';
        dragHint.textContent = currentLang === 'en' ? 'Drag to reorder packs (syncs with Vanilla)' : '拖动调整曲包顺序 · 松手即同步至原版选曲';
        document.body.appendChild(dragHint);

        plate.classList.remove('is-drag-armed');
        plate.classList.add('is-drag-source');
      };

      var onWinPointerMove = null;
      var onWinPointerUp = null;
      var onWinTouchMove = null;

      var detachWindowListeners = function () {
        if (onWinPointerMove) { window.removeEventListener('pointermove', onWinPointerMove, true); onWinPointerMove = null; }
        if (onWinPointerUp) {
          window.removeEventListener('pointerup', onWinPointerUp, true);
          window.removeEventListener('pointercancel', onWinPointerUp, true);
          onWinPointerUp = null;
        }
        if (onWinTouchMove) { window.removeEventListener('touchmove', onWinTouchMove, { capture: true }); onWinTouchMove = null; }
      };

      var finishPackDrag = function (commit) {
        detachWindowListeners();
        if (dragGhost && dragGhost.parentNode) dragGhost.parentNode.removeChild(dragGhost);
        if (dragHint && dragHint.parentNode) dragHint.parentNode.removeChild(dragHint);
        dragGhost = null;
        dragHint = null;
        clearHoldVisuals();
        lpArmed = false;
        lpDragging = false;
        if (!commit || !dragOrderChanged) return;

        // Merge visible reordered sequence back into the full non-virtual pack order
        var visibleNewIds = [];
        Array.prototype.slice.call(grid.children).forEach(function (el) {
          if (el.dataset && el.dataset.packId) visibleNewIds.push(el.dataset.packId);
        });
        var visibleSet = {};
        visibleNewIds.forEach(function (id) { visibleSet[id] = true; });
        var fullIds = [];
        var vi = 0;
        (snap && snap.packs || []).forEach(function (pk) {
          if (pk.is_virtual) return;
          if (visibleSet[pk.id]) {
            if (vi < visibleNewIds.length) fullIds.push(visibleNewIds[vi++]);
          } else {
            fullIds.push(pk.id);
          }
        });
        while (vi < visibleNewIds.length) fullIds.push(visibleNewIds[vi++]);

        sfx('diff', { rc: 3 });
        invoke('reorder_packs', { pack_ids: fullIds }).then(function (r) {
          if (r && r.snapshot) applySnapshot(r.snapshot, true);
          showToast((r && r.message) || (currentLang === 'en' ? 'Pack order synced to Vanilla' : '曲包顺序已同步至原版选曲'));
        }).catch(function (e) { showToast(e.message || e); });
      };

      plate.addEventListener('pointerdown', function (e) {
        if (e.button === 2) return;
        detachWindowListeners();
        lpArmed = false;
        lpDragging = false;
        lpConsumedClick = false;
        lpStartX = e.clientX;
        lpStartY = e.clientY;
        lpPointerId = e.pointerId;
        plate.classList.add('long-pressing');

        onWinTouchMove = function (te) {
          if (lpArmed || lpDragging) {
            te.preventDefault();
          }
        };
        window.addEventListener('touchmove', onWinTouchMove, { passive: false, capture: true });

        onWinPointerMove = function (me) {
          if (lpPointerId != null && me.pointerId !== lpPointerId) return;
          if (lpTimer) {
            if (Math.abs(me.clientX - lpStartX) > 12 || Math.abs(me.clientY - lpStartY) > 12) {
              clearHoldVisuals();
              detachWindowListeners();
            }
            return;
          }
          if (lpArmed && !lpDragging) {
            if (Math.abs(me.clientX - lpStartX) > 10 || Math.abs(me.clientY - lpStartY) > 10) {
              closePackPopover();
              startPackDrag(me.clientX, me.clientY);
            }
            return;
          }
          if (lpDragging && dragGhost) {
            me.preventDefault();
            var gx = me.clientX - dragOffsetX;
            var gy = me.clientY - dragOffsetY;
            dragGhost.style.transform = 'translate3d(' + gx.toFixed(1) + 'px,' + gy.toFixed(1) + 'px,0) scale(1.06) rotate(-1.4deg)';
            // Edge auto-scroll inside pack gallery while dragging
            if (scrollWrap && scrollWrap.getBoundingClientRect) {
              var sr = scrollWrap.getBoundingClientRect();
              if (me.clientY < sr.top + 48) scrollWrap.scrollTop -= 12;
              else if (me.clientY > sr.bottom - 48) scrollWrap.scrollTop += 12;
            }
            var overPlate = findHitPlateAtPoint(me.clientX, me.clientY);
            if (overPlate && overPlate !== plate) {
              animateFlipSwap(overPlate, me.clientX, me.clientY);
            }
          }
        };

        onWinPointerUp = function (ue) {
          if (lpPointerId != null && ue.pointerId !== lpPointerId) return;
          if (lpDragging) {
            finishPackDrag(ue.type !== 'pointercancel');
            return;
          }
          detachWindowListeners();
          if (lpArmed) {
            if (lpTimer) { clearTimeout(lpTimer); lpTimer = null; }
            plate.classList.remove('long-pressing');
            lpArmed = false;
            return;
          }
          clearHoldVisuals();
        };

        window.addEventListener('pointermove', onWinPointerMove, true);
        window.addEventListener('pointerup', onWinPointerUp, true);
        window.addEventListener('pointercancel', onWinPointerUp, true);

        lpTimer = setTimeout(function () {
          lpTimer = null;
          lpArmed = true;
          lpConsumedClick = true;
          plate.classList.remove('long-pressing');
          sfx('diff', { rc: 1 });
          openPackFloatPopover(p, plate);
        }, 280);
      });

      // Suppress Android WebView long-press context menu WITHOUT canceling active drag!
      plate.addEventListener('contextmenu', function (e) {
        e.preventDefault();
        e.stopPropagation();
      });

      plate.onclick = function () {
        if (lpConsumedClick) { lpConsumedClick = false; return; }
        sfx('pack_open');
        openPackIntoSongs(p.id);
      };
      frag.appendChild(plate);
    });
    grid.appendChild(frag);
  }

  function buildQuickDetail(s, wantDiff) {
    if (!s) return null;
    var pk = getPackById(s.pack_id);
    var diffs = asArray(s.diffs);
    var dVal = (wantDiff != null) ? Number(wantDiff) : preferredDiff;
    var chosen = diffs.find(function (d) { return d.rc === dVal; }) ||
                 diffs.find(function (d) { return d.rc === s.best_diff; }) ||
                 diffs[0] || { rc: 2, name: 'FTR', rating: 0, label: '?' };
    var chosenLocked = !!(chosen.locked || s.locked || s.playable === false);
    return {
      id: s.id,
      title: s.title,
      artist: s.artist,
      bpm: s.bpm,
      bpm_base: s.bpm_base,
      pack_id: s.pack_id,
      pack_name: pk ? pk.name : s.pack_id,
      pack_hidden: pk ? !!pk.is_hidden : false,
      side: s.side,
      side_name: s.side_name || getSideLabel(s.side),
      remote_dl: !!s.remote_dl,
      playable: !chosenLocked,
      locked: chosenLocked,
      lock_reason: chosen.lock_reason || (s.remote_dl ? 'undownloaded' : ''),
      is_custom: !!s.is_custom,
      favorite: !!s.favorite,
      active_diff: chosen.rc,
      difficulties: diffs.map(function (d) {
        return {
          rating_class: d.rc,
          rating_class_alias: Number(d.alias || 0),
          name: getDiffName(d.rc, d),
          rating: d.rating,
          rating_plus: !!d.plus,
          label: d.label,
          unlocked: d.unlocked !== false,
          downloaded: d.downloaded !== false,
          locked: !!d.locked,
          lock_reason: d.lock_reason || '',
          chart_designer: '—',
          jacket_designer: '—'
        };
      }),
      pb: getSongDiffPb(s, chosen.rc) || s.pb || null,
      telemetry: null,
      has_replay: false,
      tags: asArray(s.tags),
      jacket_urls: s.jacket_urls || null,
      _quick: true
    };
  }

  function openPackIntoSongs(packId) {
    activePackId = packId || '__all__';
    setSubtab('songs');
    var list = getFilteredSongs();
    // If BYD/ETR filter yields 0 songs in the newly opened pack, relax back to FTR so pack never appears empty
    if (!list.length && (preferredDiff === 3 || preferredDiff === 4)) {
      preferredDiff = 2;
      list = getFilteredSongs();
    }
    schedulePrefSync();
    var targetSong = null;
    if (list.length) {
      targetSong = (activeDetail && list.find(function (s) { return s.id === activeDetail.id; })) || list[0];
      if (!activeDetail || activeDetail.id !== targetSong.id || activeDetail.active_diff !== preferredDiff) {
        activeDetail = buildQuickDetail(targetSong, preferredDiff);
      }
    }
    setView('songs', 'fwd', list);
    if (targetSong) {
      renderDetail();
      var autoPlay = !snap || !snap.settings || snap.settings.auto_preview_bgm !== false;
      if (deferredSelectTimer) clearTimeout(deferredSelectTimer);
      deferredSelectTimer = setTimeout(function () {
        deferredSelectTimer = null;
        if (currentView !== 'songs') return;
        selectSong(targetSong.id, preferredDiff, autoPlay);
      }, 190);
    }
  }

  /* ==========================================================================
     LEVEL 2: Authentic Rhythm-Game Song Select Stage
     ========================================================================== */
  function songHasDiff(song, rc) {
    if (!song) return false;
    return asArray(song.diffs).some(function (x) { return Number(x.rc) === rc; });
  }

  function getFilteredSongs(overrideDiff) {
    if (!snap || !snap.songs) return [];
    var showHidden = !snap.settings || snap.settings.show_hidden_in_studio !== false;
    var visiblePackMap = {};
    var hiddenPackMap = {};
    asArray(snap.packs).forEach(function (p) {
      if (p.is_virtual) return;
      if (p.is_hidden) hiddenPackMap[p.id] = true;
      else visiblePackMap[p.id] = true;
    });
    var q = searchQuery.trim().toLowerCase();
    var rp = RATING_PRESETS[ratingPresetIdx] || RATING_PRESETS[0];
    var activeDiff = (typeof overrideDiff === 'number' && overrideDiff >= 0 && overrideDiff <= 4)
      ? overrideDiff
      : ((typeof preferredDiff === 'number' && preferredDiff >= 0 && preferredDiff <= 4)
        ? preferredDiff
        : ((activeDetail && typeof activeDetail.active_diff === 'number') ? activeDetail.active_diff : 2));

    var out = asArray(snap.songs).filter(function (s) {
      if (!s || !s.id) return false;
      if (q) {
        if (!visiblePackMap[s.pack_id] && !showHidden) return false;
      } else {
        if (activePackId === '__custom_all__' && (!s.is_custom || !visiblePackMap[s.pack_id])) return false;
        if (activePackId === '__favorites__' && (!s.favorite || !visiblePackMap[s.pack_id])) return false;
        // Always restrict All Tracks strictly to songs in visible (non-hidden) packs so totals match 1:1
        if (activePackId === '__all__' && !visiblePackMap[s.pack_id]) return false;
        if (activePackId !== '__all__' && activePackId !== '__custom_all__' && activePackId !== '__favorites__' && s.pack_id !== activePackId) return false;
      }
      if (sideFilter >= 0 && s.side !== sideFilter) return false;
      var sDiffs = asArray(s.diffs);
      // When BYD (3 / INS) or ETR (4) is selected, show ONLY tracks that actually have that difficulty!
      if (activeDiff === 3 || activeDiff === 4) {
        if (!sDiffs.some(function (d) { return d.rc === activeDiff; })) return false;
      }
      if (rp.min > 0 || rp.max < 20) {
        if (!sDiffs.some(function (d) { return d.rating >= rp.min && d.rating <= rp.max; })) return false;
      }
      if (q) {
        var hay = ((s.title || '') + ' ' + (s.artist || '') + ' ' + (s.id || '') + ' ' + (s.bpm || '') + ' ' + (s.pack_id || '') + ' ' + asArray(s.tags).join(' ')).toLowerCase();
        if (hay.indexOf(q) < 0) return false;
      }
      return true;
    });

    function isSongLockedForDiff(song, rc) {
      if (!song) return false;
      if (song.is_custom) return false;
      var dList = asArray(song.diffs);
      var match = dList.find(function (x) { return x.rc === rc; });
      if (match) return match.locked === true || match.unlocked === false || match.downloaded === false;
      return song.locked === true || song.playable === false;
    }

    out.sort(function (a, b) {
      // Always place locked / undownloaded tracks at the bottom of the list
      var aLocked = isSongLockedForDiff(a, activeDiff);
      var bLocked = isSongLockedForDiff(b, activeDiff);
      if (aLocked !== bLocked) return aLocked ? 1 : -1;

      var va, vb;
      if (sortKey === 'artist') { va = (a.artist || '').toLowerCase(); vb = (b.artist || '').toLowerCase(); }
      else if (sortKey === 'bpm') { va = a.bpm_base || 0; vb = b.bpm_base || 0; }
      else if (sortKey === 'rating') {
        var da = asArray(a.diffs).find(function (x) { return x.rc === activeDiff; });
        var db = asArray(b.diffs).find(function (x) { return x.rc === activeDiff; });
        va = (da ? da.rating : a.max_rating || 0) * 10 + (da && da.plus ? 5 : 0);
        vb = (db ? db.rating : b.max_rating || 0) * 10 + (db && db.plus ? 5 : 0);
      } else if (sortKey === 'date') { va = a.date || 0; vb = b.date || 0; }
      else if (sortKey === 'score') {
        var pa = getSongDiffPb(a, activeDiff);
        var pb = getSongDiffPb(b, activeDiff);
        va = (pa && pa.score) || -1;
        vb = (pb && pb.score) || -1;
      } else { va = (a.title || '').toLowerCase(); vb = (b.title || '').toLowerCase(); }
      if (va === vb) return a.id < b.id ? -1 : (a.id > b.id ? 1 : 0);
      var cmp = va < vb ? -1 : 1;
      return sortAsc ? cmp : -cmp;
    });
    return out;
  }

  function findFirstSongForDiff(rcVal) {
    if (typeof rcVal !== 'number' || rcVal < 0 || rcVal > 4) return null;
    var list = getFilteredSongs(rcVal);
    for (var i = 0; i < list.length; i++) {
      if (songHasDiff(list[i], rcVal)) {
        return { song: list[i], list: list, index: i };
      }
    }
    return null;
  }

  function switchToDiffAndFirstSong(rcVal) {
    var match = findFirstSongForDiff(rcVal);
    if (!match || !match.song) return false;
    preferredDiff = rcVal;
    schedulePrefSync();
    activeDetail = buildQuickDetail(match.song, rcVal);
    if (currentView === 'songs') {
      renderSongsView(match.list);
      var listEl = $('songList');
      if (listEl) {
        if (match.index === 0) {
          listEl.scrollTop = 0;
        } else {
          var row = listEl.querySelector('.track-plate[data-song-id="' + match.song.id.replace(/"/g, '\\"') + '"]');
          if (row && row.scrollIntoView) row.scrollIntoView({ block: 'nearest' });
        }
      }
    }
    renderDetail(true);
    selectSong(match.song.id, rcVal, true);
    return true;
  }

  function refreshDiffPlateJumpStates() {
    if (!activeDetail) return;
    var wrap = $('detailContent');
    if (!wrap) return;
    var plates = wrap.querySelectorAll('.diff-plate[data-rc]');
    if (!plates || !plates.length) return;
    var dList = asArray(activeDetail.difficulties);
    var diffMap = {};
    dList.forEach(function (x) { diffMap[x.rating_class] = x; });
    plates.forEach(function (btn) {
      var rcVal = Number(btn.getAttribute('data-rc'));
      if (diffMap[rcVal]) return;
      var jumpMatch = findFirstSongForDiff(rcVal);
      var canJump = !!jumpMatch;
      btn.disabled = !canJump;
      btn.classList.toggle('is-diff-jump', canJump);
      if (rcVal === 3) {
        var jumpDiff = canJump ? asArray(jumpMatch.song.diffs).find(function (x) { return Number(x.rc) === 3; }) : null;
        var jumpIns = isInsDiff(jumpDiff);
        btn.classList.toggle('d3-ins', jumpIns);
        btn.classList.toggle('d3', !jumpIns);
        var dn = btn.querySelector('.dn');
        if (dn) dn.textContent = jumpIns ? 'INS' : DIFF_NAMES[3];
      }
    });
  }

  function buildTrackPlate(s, activeDiff, selId, staggerIdx) {
    var sDiffs = asArray(s.diffs);
    var chosen = sDiffs.find(function (d) { return d.rc === activeDiff; }) ||
                 sDiffs.find(function (d) { return d.rc === s.best_diff; }) ||
                 sDiffs[0] || { rc: 2, label: '?' };
    var chosenPb = getSongDiffPb(s, chosen.rc);
    var isLocked = !s.is_custom && (chosen.locked === true || chosen.unlocked === false || chosen.downloaded === false || s.locked === true || s.playable === false);
    var lockReason = chosen.lock_reason || (chosen.downloaded === false ? 'undownloaded' : (chosen.unlocked === false ? 'locked' : (s.remote_dl ? 'undownloaded' : 'locked')));

    var plate = document.createElement('div');
    plate.className = 'track-plate' + (s.id === selId ? ' active' : '') + (isLocked ? ' is-locked' : '') + (staggerIdx != null ? ' stagger-in' : '');
    if (staggerIdx != null) plate.style.setProperty('--stagger', (staggerIdx * 20) + 'ms');
    plate.dataset.songId = s.id;

    var edge = document.createElement('div');
    edge.className = 'track-edge ' + getSideEdgeClass(s.side);
    plate.appendChild(edge);

    var tw = document.createElement('div');
    tw.className = 'track-thumb-wrap';
    var img = document.createElement('img');
    img.className = 'track-thumb';
    img.loading = 'lazy';
    img.decoding = 'async';
    img.alt = '';
    setImgWithFallback(img, getSongJacketUrls(s, chosen.rc, true));
    tw.appendChild(img);
    if (isLocked) {
      var lkb = document.createElement('span');
      lkb.className = 'lock-thumb-badge';
      lkb.innerHTML = LOCK_SVG;
      tw.appendChild(lkb);
    } else if (chosenPb && chosenPb.lamp && chosenPb.lamp !== 'none') {
      var lp = document.createElement('span');
      lp.className = 'lamp-pip lamp-' + chosenPb.lamp;
      tw.appendChild(lp);
    }

    var info = document.createElement('div');
    info.className = 'track-info';
    var tr = document.createElement('div');
    tr.className = 'track-title-row';
    var ttl = document.createElement('div');
    ttl.className = 'track-title';
    ttl.textContent = s.title || s.id;
    tr.appendChild(ttl);
    if (s.is_custom) {
      var ct = document.createElement('span');
      ct.className = 'track-custom-dot';
      ct.textContent = t('customTag');
      tr.appendChild(ct);
    } else if (isLocked) {
      var lt = document.createElement('span');
      lt.className = 'track-lock-tag';
      lt.innerHTML = LOCK_SVG + '<span></span>';
      lt.querySelector('span').textContent = (lockReason === 'locked') ? t('lockedUnlockTag') : t('lockedTag');
      tr.appendChild(lt);
    }
    var art = document.createElement('div');
    art.className = 'track-artist';
    art.textContent = s.artist || '—';

    var sub = document.createElement('div');
    sub.className = 'track-sub-row';
    var bpmEl = document.createElement('span');
    bpmEl.textContent = 'BPM ' + (s.bpm || '?');
    sub.appendChild(bpmEl);
    if (chosenPb && chosenPb.score > 0) {
      var scEl = document.createElement('span');
      scEl.textContent = chosenPb.score_text + (chosenPb.grade ? (' · ' + chosenPb.grade) : '');
      sub.appendChild(scEl);
    }
    info.appendChild(tr);
    info.appendChild(art);
    info.appendChild(sub);

    var rt = document.createElement('div');
    rt.className = 'track-right';
    var fav = document.createElement('button');
    fav.type = 'button';
    fav.className = 'fav-star' + (s.favorite ? ' on' : '');
    fav.textContent = s.favorite ? '★' : '☆';
    fav.onclick = function (e) {
      e.stopPropagation();
      sfx('fav', { on: !s.favorite });
      fav.classList.remove('pop');
      void fav.offsetWidth;
      fav.classList.add('pop');
      toggleFavorite(s.id);
    };

    var lv = document.createElement('div');
    lv.className = 'level-diamond ' + (isInsDiff(chosen) ? 'ld-3-ins' : ('ld-' + chosen.rc));
    lv.innerHTML = '<span class="ld-num"></span>';
    lv.querySelector('.ld-num').textContent = chosen.label;

    rt.appendChild(fav);
    rt.appendChild(lv);

    plate.appendChild(tw);
    plate.appendChild(info);
    plate.appendChild(rt);
    plate.onclick = function () {
      sfx('song');
      selectSong(s.id, preferredDiff, true);
      if (window.innerWidth <= 640) setSubtab('detail');
    };
    return plate;
  }

  function renderSongsView(precomputedSongs) {
    if (!snap) return;
    var seq = ++songRenderSeq;
    if (songRenderRaf) {
      cancelAnimationFrame(songRenderRaf);
      songRenderRaf = 0;
    }

    var q = searchQuery.trim();
    var pk = getPackById(activePackId);
    var heading = q
      ? (t('searchResults') + ': ' + q)
      : (activePackId === '__all__' ? t('allSongs')
        : activePackId === '__custom_all__' ? t('customSongs')
        : activePackId === '__favorites__' ? t('favorites')
        : (pk ? pk.name : activePackId));
    $('activePackTitle').textContent = heading;

    var pkActs = $('activePackActions');
    pkActs.innerHTML = '';
    // Keep top Song Select header clean: only show Edit for custom packs (hide/delete live in Pack Gallery long-press menu)
    if (!q && pk && !pk.is_virtual && pk.is_custom) {
      var ab = document.createElement('button');
      ab.type = 'button';
      ab.className = 'hud-pill';
      ab.textContent = t('editPack');
      ab.onclick = function () { sfx('modal'); openPackEditorSheet(pk, false); };
      pkActs.appendChild(ab);
    }

    var songs = Array.isArray(precomputedSongs) ? precomputedSongs : getFilteredSongs();
    $('songCountLabel').textContent = String(songs.length);
    var activeDiff = (typeof preferredDiff === 'number' && preferredDiff >= 0 && preferredDiff <= 4)
      ? preferredDiff
      : ((activeDetail && typeof activeDetail.active_diff === 'number') ? activeDetail.active_diff : 2);
    var selId = activeDetail ? activeDetail.id : '';

    var listEl = $('songList');
    var doStagger = staggerTracksNext;
    staggerTracksNext = false;
    var prevScrollTop = doStagger ? 0 : listEl.scrollTop;
    listEl.innerHTML = '';
    if (!songs.length) {
      var emp = document.createElement('div');
      emp.className = 'empty-box';
      emp.innerHTML = '<div class="empty-title"></div><div class="empty-desc"></div>';
      emp.querySelector('.empty-title').textContent = t('noMatchSongs');
      emp.querySelector('.empty-desc').textContent = t('noMatchSongsDesc');
      listEl.appendChild(emp);
      return;
    }

    var cursor = 0;
    var firstChunk = Math.min(songs.length, doStagger ? 16 : Math.max(24, Math.ceil((prevScrollTop + 900) / 70)));
    var frag0 = document.createDocumentFragment();
    for (; cursor < firstChunk; cursor++) {
      frag0.appendChild(buildTrackPlate(songs[cursor], activeDiff, selId, (doStagger && cursor < 8) ? cursor : null));
    }
    listEl.appendChild(frag0);
    if (!doStagger && prevScrollTop > 0) {
      listEl.scrollTop = prevScrollTop;
    }

    if (cursor < songs.length) {
      var appendNextChunk = function () {
        songRenderRaf = 0;
        if (seq !== songRenderSeq || currentView !== 'songs') return;
        var curSelId = activeDetail ? activeDetail.id : selId;
        var frag = document.createDocumentFragment();
        var end = Math.min(songs.length, cursor + 28);
        for (; cursor < end; cursor++) {
          frag.appendChild(buildTrackPlate(songs[cursor], activeDiff, curSelId));
        }
        listEl.appendChild(frag);
        if (cursor < songs.length) {
          songRenderRaf = requestAnimationFrame(appendNextChunk);
        }
      };
      songRenderRaf = requestAnimationFrame(appendNextChunk);
    }
    refreshDiffPlateJumpStates();
  }

  function synthesizePreviewDetail(songId, diff) {
    if (!snap || !snap.songs) return null;
    var s = snap.songs.find(function (x) { return x.id === songId; });
    if (!s) return null;
    var pk = getPackById(s.pack_id);
    var wantDiff = (diff != null) ? Number(diff) : (activeDetail ? activeDetail.active_diff : s.best_diff);
    var diffs = s.diffs || [];
    var chosen = diffs.find(function (d) { return d.rc === wantDiff; }) ||
                 diffs.find(function (d) { return d.rc === s.best_diff; }) ||
                 diffs[0] || { rc: 2, name: 'FTR', rating: 9, label: '9' };
    var extra = (snap._preview_details && snap._preview_details[songId]) || {};
    var tele = (extra.telemetry_by_diff && extra.telemetry_by_diff[String(chosen.rc)]) || extra.telemetry || {
      audio_offset: 0, tap: 412, hold: 56, arc: 148, arctap: 194, skyline: 32,
      total_objects: 810, timing_events: 4, camera_events: 0, scenecontrol_events: 0,
      bpm_main: s.bpm_base || 175, bpm_min: s.bpm_base || 175, bpm_max: s.bpm_base || 175,
      duration_ms: 132000, duration_text: '02:12', avg_nps: 6.14, peak_nps: 13
    };
    return {
      id: s.id, title: s.title, artist: s.artist, bpm: s.bpm, bpm_base: s.bpm_base,
      pack_id: s.pack_id, pack_name: pk ? pk.name : s.pack_id, pack_hidden: pk ? !!pk.is_hidden : false,
      side: s.side, side_name: s.side_name || getSideLabel(s.side),
      bg: extra.bg || (s.side === 1 ? 'base_conflict' : 'base_light'),
      version: extra.version || '5.0', date: s.date || 0,
      audio_preview: extra.audio_preview || 38000, audio_preview_end: extra.audio_preview_end || 62000,
      audio_preview_text: extra.audio_preview_text || '00:38 - 01:02',
      remote_dl: false, is_custom: !!s.is_custom, favorite: !!s.favorite,
      active_diff: chosen.rc,
      difficulties: diffs.map(function (d) {
        return {
          rating_class: d.rc, name: d.name || DIFF_NAMES[d.rc], rating: d.rating,
          rating_plus: !!d.plus, label: d.label,
          chart_designer: extra.chart_designer || 'Chart Studio',
          jacket_designer: extra.jacket_designer || 'Studio Art'
        };
      }),
      pb: getSongDiffPb(s, chosen.rc) || s.pb || null, telemetry: tele, has_replay: !!extra.has_replay,
      tags: s.tags || [], jacket_urls: s.jacket_urls || ['art/cover_default.jpg'],
      editable_song_obj: extra.editable_song_obj || null, has_asset_store: !!s.is_custom
    };
  }

  function selectSong(songId, diff, autoPlay) {
    if (deferredSelectTimer) {
      clearTimeout(deferredSelectTimer);
      deferredSelectTimer = null;
    }
    var seq = ++detailSeq;
    var diffChanged = (diff != null && Number(diff) !== preferredDiff);
    if (diff != null && !isNaN(Number(diff))) {
      preferredDiff = Number(diff);
      schedulePrefSync();
    }
    document.querySelectorAll('.track-plate').forEach(function (el) {
      el.classList.toggle('active', el.dataset.songId === songId);
    });
    if (snap && snap.songs && (!activeDetail || activeDetail.id !== songId || diffChanged)) {
      var quickSong = snap.songs.find(function (x) { return x.id === songId; });
      if (quickSong) {
        activeDetail = buildQuickDetail(quickSong, preferredDiff);
        renderDetail();
      }
    }
    if (diffChanged && currentView === 'songs') {
      renderSongsView();
    }
    invoke('get_song_detail', { song_id: songId, diff: preferredDiff, auto_play: autoPlay !== false }).then(function (res) {
      if (seq !== detailSeq) return;
      if (res && res.superseded) return;
      var det = res && res.detail;
      if (window.arkWeb && window.arkWeb.__previewMode && (!det || det.id !== songId || (diff != null && det.active_diff !== Number(diff)))) {
        det = synthesizePreviewDetail(songId, preferredDiff);
      }
      if (!det) return;
      activeDetail = det;
      if (res && res.audio) audioState = res.audio;
      // Patch detail in-place (zero jacket reload, zero #songList wipe/flicker!)
      renderDetail(false);
    }).catch(function (err) { showToast(err.message || err); });
  }

  function toggleFavorite(songId) {
    invoke('toggle_favorite', { song_id: songId }).then(function (res) {
      if (!res) return;
      var nextFav = !!res.favorite;
      if (window.arkWeb && window.arkWeb.__previewMode && res.preview_mock && snap && snap.songs) {
        var cur = snap.songs.find(function (x) { return x.id === songId; });
        nextFav = cur ? !cur.favorite : true;
      }
      if (snap && snap.songs) {
        snap.songs.forEach(function (s) { if (s.id === songId) s.favorite = nextFav; });
      }
      if (activeDetail && activeDetail.id === songId) activeDetail.favorite = nextFav;
      if (snap && snap.packs) {
        var favCount = (snap.songs || []).filter(function (x) { return x.favorite; }).length;
        snap.packs.forEach(function (p) { if (p.id === '__favorites__') p.song_count = favCount; });
      }
      // Update star DOM in-place so #songList NEVER flashes or jumps scroll position!
      if (currentView === 'songs') {
        var listEl = $('songList');
        var targetPlate = listEl ? listEl.querySelector('.track-plate[data-song-id="' + songId.replace(/"/g, '\\"') + '"]') : null;
        if (activePackId === '__favorites__' && !nextFav && targetPlate && targetPlate.parentNode) {
          targetPlate.parentNode.removeChild(targetPlate);
          var remCount = listEl.querySelectorAll('.track-plate').length;
          $('songCountLabel').textContent = String(remCount);
          if (remCount === 0) renderSongsView();
        } else if (targetPlate) {
          var listStar = targetPlate.querySelector('.fav-star');
          if (listStar) {
            listStar.classList.toggle('on', nextFav);
            listStar.textContent = nextFav ? '★' : '☆';
          }
        }
        if (activeDetail && activeDetail.id === songId) {
          var heroStar = $('detailContent') && $('detailContent').querySelector('.fav-star');
          if (heroStar) {
            heroStar.classList.toggle('on', nextFav);
            heroStar.textContent = nextFav ? '★' : '☆';
          }
        }
      } else {
        renderPackGallery();
      }
    }).catch(function (err) { showToast(err.message || err); });
  }

  function populateTelemetryBody(teleWrap, d) {
    if (!teleWrap) return;
    teleWrap.innerHTML = '';
    if (d.telemetry) {
      var tele = d.telemetry;
      var tot = Math.max(1, tele.total_objects || 0);
      var bar = document.createElement('div');
      bar.className = 'note-bar';
      [['nb-tap', tele.tap || 0], ['nb-hold', tele.hold || 0], ['nb-arc', tele.arc || 0], ['nb-arctap', tele.arctap || 0]].forEach(function (pair) {
        var seg = document.createElement('div');
        seg.className = pair[0];
        seg.style.width = ((pair[1] / tot) * 100).toFixed(1) + '%';
        bar.appendChild(seg);
      });
      teleWrap.appendChild(bar);

      var leg = document.createElement('div');
      leg.className = 'note-legend';
      [
        ['#0ea5e9', t('tap') + ' ' + (tele.tap || 0)],
        ['#10b981', t('hold') + ' ' + (tele.hold || 0)],
        ['#8b5cf6', t('arc') + ' ' + (tele.arc || 0)],
        ['#f59e0b', t('arctap') + ' ' + (tele.arctap || 0)]
      ].forEach(function (pair) {
        var sp = document.createElement('span');
        sp.innerHTML = '<i class="legend-dot" style="background:' + pair[0] + '"></i>';
        sp.appendChild(document.createTextNode(pair[1]));
        leg.appendChild(sp);
      });
      teleWrap.appendChild(leg);
    } else if (!d._quick) {
      var tip = document.createElement('div');
      tip.style.cssText = 'font-size:11px;color:var(--ink-3);';
      tip.textContent = t('noAffTip');
      teleWrap.appendChild(tip);
    }
  }

  function populateTelemetryChips(chipsEl, d) {
    if (!chipsEl) return;
    if (d.telemetry) {
      var tele = d.telemetry;
      chipsEl.innerHTML =
        '<span>' + t('notes') + ' <b>' + (tele.total_objects || 0) + '</b></span>' +
        '<span>' + t('duration') + ' <b>' + (tele.duration_text || '—') + '</b></span>' +
        '<span>' + t('avgNps') + ' <b>' + (tele.avg_nps || 0) + '/s</b></span>' +
        '<span>' + t('peakNps') + ' <b>' + (tele.peak_nps || 0) + '/s</b></span>';
    } else {
      chipsEl.textContent = d.audio_preview_text || '';
    }
  }

  function renderDetail(forceRebuild) {
    var wrap = $('detailContent');
    var aura = $('bgSongAura');
    if (!activeDetail) {
      wrap.dataset.heroKey = '';
      aura.classList.remove('visible');
      wrap.innerHTML = '<div class="empty-box"><div class="empty-title"></div><div class="empty-desc"></div></div>';
      wrap.querySelector('.empty-title').textContent = t('selectSongTitle');
      wrap.querySelector('.empty-desc').textContent = t('selectSongDesc');
      return;
    }

    var d = activeDetail;
    var dList = asArray(d.difficulties);
    var curDiffObj = dList.find(function (x) { return x.rating_class === d.active_diff; }) || {};
    var diffMap = {};
    dList.forEach(function (x) { diffMap[x.rating_class] = x; });
    var playingThis = audioState.is_playing && audioState.playing_song_id === d.id;

    var heroKey = d.id + ':' + d.active_diff;
    var heroChanged = heroKey !== lastRenderedHeroKey;

    // Fast in-place patch when refreshing the SAME song & difficulty (e.g. quick detail -> full RPC):
    // preserves <img class="hero-jacket-img"> and pedestal DOM so switching tracks NEVER flashes!
    if (!forceRebuild && wrap.dataset.heroKey === heroKey && wrap.querySelector('.pedestal-top')) {
      lastRenderedHeroKey = heroKey;
      var hcPatch = document.getElementById('heroCredits');
      if (hcPatch) {
        hcPatch.textContent = t('chartDesigner') + ': ' + (curDiffObj.chart_designer || '—') + '  ·  ' + (d.pack_name || d.pack_id);
      }
      var srPatch = document.getElementById('heroScoreRow');
      if (srPatch) {
        var scoreText = (d.pb && d.pb.score > 0) ? d.pb.score_text : t('noScore');
        var sbPatch = srPatch.querySelector('.score-big');
        if (sbPatch && sbPatch.textContent !== scoreText) sbPatch.textContent = scoreText;
        var gsPatch = srPatch.querySelector('.grade-stamp');
        if (d.pb && d.pb.grade) {
          if (!gsPatch) {
            gsPatch = document.createElement('span');
            gsPatch.className = 'grade-stamp';
            srPatch.appendChild(gsPatch);
          }
          gsPatch.textContent = d.pb.grade;
        } else if (gsPatch && gsPatch.parentNode) {
          gsPatch.parentNode.removeChild(gsPatch);
        }
      }
      var pedPatch = wrap.querySelector('.jacket-pedestal');
      if (pedPatch) {
        var existingLr = pedPatch.querySelector('.lamp-ribbon');
        if (d.pb && d.pb.lamp && d.pb.lamp !== 'none') {
          if (!existingLr) {
            existingLr = document.createElement('div');
            pedPatch.appendChild(existingLr);
          }
          existingLr.className = 'lamp-ribbon lr-' + d.pb.lamp;
          existingLr.textContent = d.pb.lamp === 'pm' ? 'PURE MEMORY' : d.pb.lamp === 'fr' ? 'FULL RECALL' : d.pb.lamp === 'clear' ? 'TRACK COMPLETE' : 'TRACK LOST';
        } else if (existingLr && existingLr.parentNode) {
          existingLr.parentNode.removeChild(existingLr);
        }
      }
      populateTelemetryChips(document.getElementById('teleChips'), d);
      populateTelemetryBody(document.getElementById('teleBody'), d);
      syncAudioUi();
      return;
    }

    lastRenderedHeroKey = heroKey;
    wrap.dataset.heroKey = heroKey;
    wrap.innerHTML = '';

    // 1. Floating Jacket Pedestal + Headline Typography
    var top = document.createElement('div');
    top.className = 'pedestal-top' + (heroChanged ? ' anim-in' : '');

    var ped = document.createElement('div');
    ped.className = 'jacket-pedestal';
    ped.innerHTML =
      '<svg class="prism-halo" viewBox="0 0 200 200" fill="none">' +
        '<polygon points="100,4 196,100 100,196 4,100" stroke="currentColor" stroke-opacity="0.22" stroke-width="1"/>' +
        '<circle cx="100" cy="100" r="88" stroke="currentColor" stroke-opacity="0.16" stroke-width="1" stroke-dasharray="6 6"/>' +
      '</svg>' +
      '<div class="jacket-diamond-frame"><img class="hero-jacket-img" alt=""></div>';
    var img = ped.querySelector('.hero-jacket-img');
    img.alt = d.title;
    setImgWithFallback(img, getSongJacketUrls(d, d.active_diff, false), function (loadedSrc) {
      aura.style.backgroundImage = 'url("' + loadedSrc.replace(/"/g, '\\"') + '")';
      if (currentView === 'songs') aura.classList.add('visible');
    });

    if (d.pb && d.pb.lamp && d.pb.lamp !== 'none') {
      var lr = document.createElement('div');
      lr.className = 'lamp-ribbon lr-' + d.pb.lamp;
      lr.textContent = d.pb.lamp === 'pm' ? 'PURE MEMORY' : d.pb.lamp === 'fr' ? 'FULL RECALL' : d.pb.lamp === 'clear' ? 'TRACK COMPLETE' : 'TRACK LOST';
      ped.appendChild(lr);
    }
    var bpmTag = document.createElement('div');
    bpmTag.className = 'bpm-tag';
    bpmTag.textContent = 'BPM ' + (d.bpm || '?') + ' · ' + getSideLabel(d.side);
    ped.appendChild(bpmTag);

    var hl = document.createElement('div');
    hl.className = 'hero-headline';
    var htw = document.createElement('div');
    htw.className = 'hero-title-wrap';
    var ht = document.createElement('div');
    ht.className = 'hero-title';
    ht.textContent = d.title;
    var fav = document.createElement('button');
    fav.type = 'button';
    fav.className = 'fav-star' + (d.favorite ? ' on' : '');
    fav.textContent = d.favorite ? '★' : '☆';
    fav.onclick = function () {
      sfx('fav', { on: !d.favorite });
      fav.classList.add('pop');
      toggleFavorite(d.id);
    };
    htw.appendChild(ht);
    htw.appendChild(fav);

    var ha = document.createElement('div');
    ha.className = 'hero-artist';
    ha.textContent = d.artist || 'Unknown Artist';

    var hc = document.createElement('div');
    hc.className = 'hero-credits';
    hc.id = 'heroCredits';
    hc.textContent = t('chartDesigner') + ': ' + (curDiffObj.chart_designer || '—') + '  ·  ' + (d.pack_name || d.pack_id);

    var sr = document.createElement('div');
    sr.className = 'hero-score-row';
    sr.id = 'heroScoreRow';
    var sb = document.createElement('div');
    sb.className = 'score-big';
    sb.textContent = (d.pb && d.pb.score > 0) ? d.pb.score_text : t('noScore');
    if (heroChanged && d.pb && d.pb.score > 0) {
      animateScoreRoll(sb, d.pb.score, d.pb.score_text);
    }
    sr.appendChild(sb);
    if (d.pb && d.pb.grade) {
      var gs = document.createElement('span');
      gs.className = 'grade-stamp';
      gs.textContent = d.pb.grade;
      sr.appendChild(gs);
    }

    hl.appendChild(htw);
    hl.appendChild(ha);
    hl.appendChild(hc);
    hl.appendChild(sr);
    top.appendChild(ped);
    top.appendChild(hl);
    wrap.appendChild(top);

    // 2. 5 Slanted Crystalline Difficulty Plates (including Arcaea 7.3 INS alias, per-diff lock badge,
    //    and cross-track difficulty jump when current song lacks that difficulty but other songs in the
    //    current pack/filter have it — never traps the user on BYD-only charts!)
    var dPlates = document.createElement('div');
    dPlates.className = 'diff-plates';
    for (var rc = 0; rc <= 4; rc++) {
      (function (rcVal) {
        var info = diffMap[rcVal];
        var jumpMatch = info ? null : findFirstSongForDiff(rcVal);
        var canJump = !info && !!jumpMatch;
        var jumpDiff = (canJump && rcVal === 3)
          ? asArray(jumpMatch.song.diffs).find(function (x) { return Number(x.rc) === 3; })
          : null;
        var diffLocked = !!(info && !d.is_custom && (info.locked === true || info.unlocked === false || info.downloaded === false));
        var insFlag = isInsDiff(info || jumpDiff);
        var btn = document.createElement('button');
        btn.type = 'button';
        btn.setAttribute('data-rc', String(rcVal));
        btn.className = 'diff-plate ' + (insFlag ? 'd3-ins' : ('d' + rcVal))
          + (d.active_diff === rcVal ? ' active' : '')
          + (diffLocked ? ' is-diff-locked' : '')
          + (canJump ? ' is-diff-jump' : '');
        btn.disabled = !info && !canJump;
        btn.innerHTML =
          '<span class="dn">' + (insFlag ? 'INS' : DIFF_NAMES[rcVal]) + '</span>' +
          '<span class="dr">' + (info ? info.label : '—') + '</span>' +
          (diffLocked ? ('<span class="diff-lock-pip">' + LOCK_SVG + '</span>') : '');
        btn.onclick = function () {
          if (info) {
            sfx('diff', { rc: rcVal });
            selectSong(d.id, rcVal, true);
          } else {
            var liveMatch = findFirstSongForDiff(rcVal);
            if (!liveMatch) return;
            sfx('diff', { rc: rcVal });
            switchToDiffAndFirstSong(rcVal);
          }
        };
        dPlates.appendChild(btn);
      })(rc);
    }
    wrap.appendChild(dPlates);

    // 3. Compact Crystalline Audio + AFF Telemetry Strip
    var strip = document.createElement('div');
    strip.className = 'tele-strip';
    var tRow = document.createElement('div');
    tRow.className = 'tele-top-row';

    var playPrev = document.createElement('button');
    playPrev.type = 'button';
    playPrev.id = 'btnPreviewToggle';
    playPrev.className = 'wave-btn' + (playingThis ? ' active' : '');
    playPrev.innerHTML = '<span class="wave-bars' + (playingThis ? ' playing' : '') + '"><span></span><span></span><span></span></span><span class="wave-label"></span>';
    playPrev.querySelector('.wave-label').textContent = playingThis ? t('pausePreview') : t('preview');
    playPrev.onclick = function () {
      sfx('tap');
      invoke('audio_toggle_play', { song_id: d.id, diff: d.active_diff }).then(function (st) {
        if (st) {
          if (window.arkWeb && window.arkWeb.__previewMode) {
            var willPlay = !(audioState.is_playing && audioState.playing_song_id === d.id);
            audioState = {
              is_playing: willPlay,
              playing_song_id: willPlay ? d.id : '',
              muted: false,
              start_ms: d.audio_preview || 42000,
              end_ms: d.audio_preview_end || 68000,
              position_ms: d.audio_preview || 42000,
              progress: 0
            };
            updatePreviewAudioSimulator();
          } else {
            audioState = st;
          }
          syncAudioUi();
        }
      }).catch(function () {});
    };

    var muteBtn = document.createElement('button');
    muteBtn.type = 'button';
    muteBtn.id = 'btnPreviewMute';
    muteBtn.className = 'wave-btn' + (audioState.muted ? ' active' : '');
    muteBtn.textContent = audioState.muted ? t('muted') : t('mute');
    muteBtn.onclick = function () {
      sfx('tap');
      invoke('audio_toggle_mute', { song_id: d.id, diff: d.active_diff }).then(function (st) {
        if (st) {
          if (window.arkWeb && window.arkWeb.__previewMode) {
            audioState.muted = !audioState.muted;
            if (audioState.muted) { audioState.is_playing = false; updatePreviewAudioSimulator(); }
          } else {
            audioState = st;
          }
          syncAudioUi();
        }
      }).catch(function () {});
    };
    tRow.appendChild(playPrev);
    tRow.appendChild(muteBtn);

    // Interactive Audio Preview Progress Scrubber
    var scrubRow = document.createElement('div');
    scrubRow.className = 'audio-scrubber-row';
    var scrubber = document.createElement('div');
    scrubber.className = 'audio-scrubber';
    scrubber.innerHTML = '<div class="audio-scrubber-track"><div class="audio-scrubber-fill" id="audioScrubFill"></div></div>';
    scrubber.onclick = function (e) {
      var rect = scrubber.getBoundingClientRect();
      var ratio = Math.max(0, Math.min(0.99, (e.clientX - rect.left) / Math.max(1, rect.width)));
      sfx('tap');
      audioState.progress = ratio;
      if (audioState.end_ms > audioState.start_ms) {
        audioState.position_ms = Math.floor(audioState.start_ms + (audioState.end_ms - audioState.start_ms) * ratio);
      }
      syncAudioUi();
      invoke('audio_seek', { ratio: ratio }).then(function (st) {
        if (st && !(window.arkWeb && window.arkWeb.__previewMode)) {
          audioState = st;
          syncAudioUi();
        }
      }).catch(function () {});
    };
    var timeLbl = document.createElement('span');
    timeLbl.className = 'audio-time-label';
    timeLbl.id = 'audioTimeLabel';
    scrubRow.appendChild(scrubber);
    scrubRow.appendChild(timeLbl);

    var teleChips = document.createElement('div');
    teleChips.className = 'tele-chips';
    teleChips.id = 'teleChips';
    populateTelemetryChips(teleChips, d);
    tRow.appendChild(teleChips);
    strip.appendChild(tRow);
    strip.appendChild(scrubRow);

    var teleBody = document.createElement('div');
    teleBody.id = 'teleBody';
    populateTelemetryBody(teleBody, d);
    strip.appendChild(teleBody);
    wrap.appendChild(strip);
    syncAudioUi();

    // 4. Clean High-Frequency START Launchpad (zero duplication with Quick Dock below)
    var lp = document.createElement('div');
    lp.className = 'launchpad';

    var diffIsLocked = !d.is_custom && (curDiffObj.locked === true || curDiffObj.unlocked === false || curDiffObj.downloaded === false);
    var isLocked = diffIsLocked || (d.locked === true || d.playable === false);
    var activeLockReason = curDiffObj.lock_reason || d.lock_reason || (curDiffObj.downloaded === false ? 'undownloaded' : (curDiffObj.unlocked === false ? 'locked' : 'undownloaded'));
    var playBtn = document.createElement('button');
    playBtn.type = 'button';
    playBtn.className = 'btn-play-wing' + (isLocked ? ' is-locked' : '');
    if (isLocked) {
      playBtn.innerHTML = '<span style="width:17px;height:17px;display:inline-flex">' + LOCK_SVG + '</span><span></span>';
      playBtn.querySelector('span:last-child').textContent = (activeLockReason === 'locked') ? t('lockedUnlockPlay') : t('lockedPlay');
      playBtn.onclick = function () {
        playSymmetricExit('back', 'switch_to_native');
      };
    } else {
      playBtn.innerHTML = '<svg class="ico" viewBox="0 0 24 24" fill="currentColor"><path d="M6 4l15 8-15 8V4z"/></svg><span></span>';
      playBtn.querySelector('span').textContent = t('play') + ' · ' + getDiffName(d.active_diff, curDiffObj) + (curDiffObj.label ? (' ' + curDiffObj.label) : '');
      playBtn.onclick = function () {
        if (launchingGameplay) return;
        launchingGameplay = true;
        // Let vanilla Arcaea handle gameplay loading, shutter & SFX natively (no duplicate mod curtain/SFX)
        invoke('launch_play', { song_id: d.id, diff: d.active_diff }).then(function () {
          setTimeout(function () { launchingGameplay = false; }, 1200);
        }, function (err) {
          launchingGameplay = false;
          sfx('error');
          showToast((err && err.message) || err);
        });
      };
    }
    lp.appendChild(playBtn);

    if (d.has_replay && !isLocked) {
      var repBtn = document.createElement('button');
      repBtn.type = 'button';
      repBtn.className = 'launch-sub-btn';
      repBtn.textContent = t('replay');
      repBtn.onclick = function () {
        if (launchingGameplay) return;
        launchingGameplay = true;
        invoke('launch_replay', { song_id: d.id, diff: d.active_diff }).then(function () {
          setTimeout(function () { launchingGameplay = false; }, 1200);
        }, function (err) {
          launchingGameplay = false;
          sfx('error');
          showToast((err && err.message) || err);
        });
      };
      lp.appendChild(repBtn);
    }

    var cfgBtn = document.createElement('button');
    cfgBtn.type = 'button';
    cfgBtn.className = 'launch-sub-btn';
    cfgBtn.textContent = t('modConfig');
    cfgBtn.onclick = function () { sfx('modal'); openToolsSheet('settings'); };
    lp.appendChild(cfgBtn);

    if (d.is_custom) {
      var eBtn = document.createElement('button');
      eBtn.type = 'button';
      eBtn.className = 'launch-sub-btn';
      eBtn.textContent = t('edit');
      eBtn.onclick = function () { sfx('modal'); openSongEditorSheet(d); };
      lp.appendChild(eBtn);

      var moreBtn = document.createElement('button');
      moreBtn.type = 'button';
      moreBtn.className = 'launch-sub-btn';
      moreBtn.textContent = '⋯';
      moreBtn.title = t('moreActions');
      moreBtn.onclick = function () {
        sfx('modal');
        openSheet('song_more', d.title, d.id);
        var sBody = $('sheetBody');
        var actList = document.createElement('div');
        actList.className = 'pack-ctx-actions';
        var mv = document.createElement('button');
        mv.type = 'button'; mv.className = 'pack-ctx-btn';
        mv.innerHTML = '<span></span><span>›</span>';
        mv.querySelector('span:first-child').textContent = t('move');
        mv.onclick = function () { sfx(); openMovePackSheet(d); };
        actList.appendChild(mv);

        var dl = document.createElement('button');
        dl.type = 'button'; dl.className = 'pack-ctx-btn danger';
        dl.textContent = t('del');
        dl.onclick = function () {
          sfx();
          if (!dl.dataset.armed) { dl.dataset.armed = '1'; dl.className = 'pack-ctx-btn danger-armed'; dl.textContent = t('confirmDel') + ' · ' + d.title; return; }
          invoke('delete_song', { song_id: d.id }).then(function (res) {
            showToast((res && res.message) || t('del')); closeSheet();
            if (res && res.snapshot) applySnapshot(res.snapshot, true);
          }).catch(function (err) { showToast(err.message || err); });
        };
        actList.appendChild(dl);
        sBody.appendChild(actList);
      };
      lp.appendChild(moreBtn);
    }
    wrap.appendChild(lp);

    // 5. Streamlined, User-Configurable Quick Dock (Gameplay / Replay + user-pinned Mod Configs with aliases)
    if (topbarPrefs.song_mod_dock !== false && (!snap || !snap.settings || snap.settings.enable_mod_dock !== false)) {
      var dockItems = getVisibleDockItems();
      var dockBar = document.createElement('div');
      dockBar.className = 'mod-dock-strip';
      var lbl = document.createElement('span');
      lbl.className = 'dock-strip-label';
      lbl.textContent = t('dockLabel');
      dockBar.appendChild(lbl);
      dockItems.forEach(function (it) {
        dockBar.appendChild(buildDockChip(it));
      });
      dockBar.appendChild(buildDockConfigureBtn());
      wrap.appendChild(dockBar);
    }
  }

  /* ==========================================================================
     Game Sheets & Editors
     ========================================================================== */
  function removePinnedSheetTabs() {
    var sheet = $('overlaySheet');
    if (!sheet) return;
    sheet.querySelectorAll('.tabs-bar-pinned').forEach(function (el) {
      if (el.parentNode) el.parentNode.removeChild(el);
    });
  }

  function openSheet(kind, title, sub) {
    removePinnedSheetTabs();
    activeSheet = kind;
    $('sheetTitle').textContent = title || '';
    $('sheetSub').textContent = sub || '';
    $('sheetBody').innerHTML = '';
    $('sheetFoot').innerHTML = '';
    $('overlayRoot').hidden = false;
  }

  function closeSheet(skipCancelPreview) {
    removePinnedSheetTabs();
    if (!skipCancelPreview && activeSheet === 'import_preview' && pendingPreviewPlanId) {
      var pid = pendingPreviewPlanId;
      pendingPreviewPlanId = null;
      invoke('import_cancel_plan', { plan_id: pid }).catch(function () {});
    }
    activeSheet = null;
    $('overlayRoot').hidden = true;
  }

  function refreshFullSnapshot(keepSelection) {
    var keep = (keepSelection !== false);
    return invoke('get_snapshot', { refresh: keep }).then(function (res) {
      if (!keep && !introDone && !entryCoverDone) {
        // Hold initial DOM construction until the crystal entry wings finish sweeping closed
        // so warm 2nd+ opens play the full 60fps entry animation with zero compositor stall!
        pendingInitialSnap = res;
        playIntroCurtain();
        return;
      }
      applySnapshot(res, keep);
    }).catch(function (err) {
      showToast(err && err.message ? err.message : err);
      playIntroCurtain();
    });
  }

  function openImportPreviewSheet(preview) {
    if (!preview || !preview.plan_id) return;
    pendingPreviewPlanId = preview.plan_id;
    var isSingle = !!preview.is_single_song;
    var ready = asArray(preview.ready_songs);
    var inc = asArray(preview.incomplete_songs);
    var plannedPacks = asArray(preview.packs);
    var availPacks = asArray(preview.available_packs);
    var notes = asArray(preview.notes);

    var titleStr = isSingle
      ? (currentLang === 'en' ? 'Confirm Single Song Import' : '单曲导入确认')
      : (currentLang === 'en' ? 'Confirm Pack / Batch Import' : '批量 / 聚合曲库导入确认');
    var subStr = (preview.source_label ? (preview.source_label + ' · ') : '') +
      (currentLang === 'en'
        ? (ready.length + ' ready' + (inc.length ? (', ' + inc.length + ' incomplete') : ''))
        : (ready.length + ' 首可导入' + (inc.length ? (' · ' + inc.length + ' 首待补全') : '')));
    openSheet('import_preview', titleStr, subStr);

    var body = $('sheetBody');
    var foot = $('sheetFoot');
    var targetSelectEl = null;
    var newPackBox = null;

    var buildPackSelectOptions = function (defaultVal, includeKeepPlanned, missingAutoPack) {
      var html = '';
      if (includeKeepPlanned) {
        html += '<option value="__keep_planned__">' +
          (currentLang === 'en' ? 'Keep packlist / songlist assignment (Recommended)' : '按 packlist / songlist 自动归属（推荐）') +
          '</option>';
      }
      if (missingAutoPack) {
        html += '<option value="' + missingAutoPack.id.replace(/"/g, '&quot;') + '">' +
          (currentLang === 'en' ? ('Create new pack from songlist: ' + missingAutoPack.id) : ('按 songlist 自动新建曲包：' + missingAutoPack.id)) +
          '</option>';
      }
      var customAvail = availPacks.filter(function (p) { return p.is_custom; });
      var officialAvail = availPacks.filter(function (p) { return !p.is_custom; });
      if (customAvail.length) {
        html += '<optgroup label="' + (currentLang === 'en' ? 'Custom Packs (Visible)' : '现有自制曲包（非隐藏）') + '">';
        customAvail.forEach(function (p) {
          html += '<option value="' + p.id.replace(/"/g, '&quot;') + '">' + p.name.replace(/</g, '&lt;') + ' (' + p.id + ')</option>';
        });
        html += '</optgroup>';
      }
      if (officialAvail.length) {
        html += '<optgroup label="' + (currentLang === 'en' ? 'Official Packs (Visible)' : '现有官方曲包（非隐藏）') + '">';
        officialAvail.forEach(function (p) {
          html += '<option value="' + p.id.replace(/"/g, '&quot;') + '">' + p.name.replace(/</g, '&lt;') + ' (' + p.id + ')</option>';
        });
        html += '</optgroup>';
      }
      html += '<option value="__create_new__">' + (currentLang === 'en' ? '+ Create New Custom Pack...' : '+ 新建自定义曲包...') + '</option>';
      return html;
    };

    if (isSingle && (ready[0] || inc[0])) {
      var s0 = ready[0] || inc[0];
      var hero = document.createElement('div');
      hero.className = 'imp-hero-card';
      var diffsHtml = asArray(s0.diffs).map(function (d) {
        return '<span class="imp-pill">' + d.name + ' ' + d.label + '</span>';
      }).join('');
      var mediaHtml =
        '<span class="imp-pill ' + (s0.has_audio ? 'ok' : 'warn') + '">' + (s0.has_audio ? '音频 ✓' : '缺少音频') + '</span>' +
        '<span class="imp-pill ' + (s0.has_jacket ? 'ok' : 'warn') + '">' + (s0.has_jacket ? '曲绘 ✓' : '占位曲绘') + '</span>' +
        (s0.has_preview ? '<span class="imp-pill ok">试听 ✓</span>' : '');
      hero.innerHTML =
        '<div class="imp-hero-title"></div>' +
        '<div class="imp-hero-sub"></div>' +
        '<div class="imp-pill-row">' + diffsHtml + mediaHtml + '</div>';
      hero.querySelector('.imp-hero-title').textContent = s0.title;
      hero.querySelector('.imp-hero-sub').textContent =
        (s0.artist || 'Unknown Artist') + ' · BPM ' + (s0.bpm || '?') + ' · ' + getSideLabel(s0.side) + ' · ID: ' + s0.song_id;
      body.appendChild(hero);

      // Clear guidance when songlist references missing pack or Arcaea/official pack
      if (s0.set_status === 'official_or_arcaea') {
        var b1 = document.createElement('div');
        b1.className = 'imp-banner';
        b1.textContent = currentLang === 'en'
          ? ('songlist references Arcaea / official pack "' + s0.raw_set + '". Please choose a visible target pack below (defaults to Custom Pack).')
          : ('提示：songlist 中指定的曲包为 "' + s0.raw_set + '"（Arcaea / 官方包），已默认归入自制谱曲包，你也可以在下方任意选择现有非隐藏曲包。');
        body.appendChild(b1);
      } else if (s0.set_status === 'missing') {
        var b2 = document.createElement('div');
        b2.className = 'imp-banner';
        b2.textContent = currentLang === 'en'
          ? ('songlist references pack "' + s0.raw_set + '" which does not exist yet. Choose an existing visible pack or auto-create it.')
          : ('提示：songlist 中指定的曲包 "' + s0.raw_set + '" 当前不存在。你可以选择放入任意现有非隐藏曲包，或选择自动新建该曲包。');
        body.appendChild(b2);
      } else if (s0.set_status === 'unset') {
        var b3 = document.createElement('div');
        b3.className = 'imp-banner info';
        b3.textContent = currentLang === 'en'
          ? 'songlist did not declare a pack. Choose any visible target pack below.'
          : '提示：songlist 未指定曲包，请在下方选择要放入的目标曲包。';
        body.appendChild(b3);
      }

      var autoPk = plannedPacks.find(function (pk) { return pk.auto_created && pk.id === s0.target_pack_id; });
      var pickerBlock = document.createElement('div');
      pickerBlock.className = 'card-block';
      pickerBlock.innerHTML =
        '<div class="field full"><label>' + (currentLang === 'en' ? 'Target Pack (Visible Packs)' : '将要放入的目标曲包（现有非隐藏曲包）') + '</label>' +
        '<select id="impTargetPack">' + buildPackSelectOptions(s0.target_pack_id, false, autoPk) + '</select></div>';
      body.appendChild(pickerBlock);
      targetSelectEl = pickerBlock.querySelector('#impTargetPack');
      var desiredTarget = s0.target_pack_id || (availPacks[0] ? availPacks[0].id : 'chart_studio_custom');
      targetSelectEl.value = desiredTarget;
      if (targetSelectEl.selectedIndex < 0 && targetSelectEl.options.length > 0) {
        targetSelectEl.selectedIndex = 0;
      }
    } else {
      // Multi-song / Aggregated songlist & packlist preview
      var sumCard = document.createElement('div');
      sumCard.className = 'imp-hero-card';
      var tags = [];
      if (preview.has_packlist) tags.push('<span class="imp-pill">packlist · ' + plannedPacks.filter(function (x) { return !x.auto_created; }).length + ' 曲包</span>');
      if (preview.has_shared_songlist) tags.push('<span class="imp-pill">聚合 songlist · ' + (preview.shared_songlist_count || 0) + ' 首</span>');
      tags.push('<span class="imp-pill ok">可导入 ' + ready.length + ' 首</span>');
      if (inc.length) tags.push('<span class="imp-pill warn">待补全 ' + inc.length + ' 首</span>');
      if (preview.nested_archive_count > 0) tags.push('<span class="imp-pill">嵌套压缩包 ' + preview.nested_archive_count + ' 个</span>');
      sumCard.innerHTML =
        '<div class="imp-hero-title">' + (currentLang === 'en' ? 'Bundle Analysis Summary' : '聚合曲包 / 多曲目解析结果') + '</div>' +
        '<div class="imp-pill-row">' + tags.join('') + '</div>';
      body.appendChild(sumCard);

      if (notes.length) {
        var nb = document.createElement('div');
        nb.className = 'imp-banner info';
        nb.textContent = notes.join('；');
        body.appendChild(nb);
      }

      if (plannedPacks.length) {
        var pkBlock = document.createElement('div');
        pkBlock.className = 'card-block';
        pkBlock.innerHTML = '<div class="card-block-title">' + (currentLang === 'en' ? 'Detected Packs' : '识别到的曲包') + ' (' + plannedPacks.length + ')</div>';
        plannedPacks.forEach(function (pk) {
          var row = document.createElement('div');
          row.className = 'item-row';
          row.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
          row.querySelector('.item-row-title').textContent = pk.name + (pk.auto_created ? ' [自动补建]' : ' [packlist]');
          row.querySelector('.item-row-sub').textContent = pk.id + ' · ' + (t('sec_' + pk.section) || pk.section) + (pk.has_cover ? ' · 含封面' : '');
          pkBlock.appendChild(row);
        });
        body.appendChild(pkBlock);
      }

      var hasSpecialSet = ready.some(function (s) { return s.set_status === 'missing' || s.set_status === 'official_or_arcaea'; });
      var batchBlock = document.createElement('div');
      batchBlock.className = 'card-block';
      batchBlock.innerHTML =
        '<div class="field full"><label>' +
          (currentLang === 'en' ? 'Target Pack Assignment' : '目标曲包归属（可选统一放入现有非隐藏曲包）') +
        '</label><select id="impTargetPack">' + buildPackSelectOptions('__keep_planned__', true, null) + '</select></div>';
      if (hasSpecialSet && !preview.has_packlist) {
        var tip = document.createElement('div');
        tip.style.cssText = 'font-size:11.5px;color:var(--warn);font-weight:600;';
        tip.textContent = currentLang === 'en'
          ? 'Some songs reference missing or Arcaea packs — you can unify them into any visible pack above.'
          : '部分曲目的 songlist 指向不存在或 Arcaea 官方曲包，可在上方统一指定目标曲包。';
        batchBlock.appendChild(tip);
      }
      body.appendChild(batchBlock);
      targetSelectEl = batchBlock.querySelector('#impTargetPack');
      targetSelectEl.value = '__keep_planned__';

      if (ready.length) {
        var sListWrap = document.createElement('div');
        sListWrap.className = 'card-block';
        sListWrap.innerHTML = '<div class="card-block-title">' + (currentLang === 'en' ? 'Tracks to Import' : '即将导入的曲目') + ' (' + ready.length + ')</div>';
        var slist = document.createElement('div');
        slist.className = 'imp-song-list';
        ready.slice(0, 60).forEach(function (s) {
          var row = document.createElement('div');
          row.className = 'item-row';
          row.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
          row.querySelector('.item-row-title').textContent = s.title + ' · ' + s.artist;
          row.querySelector('.item-row-sub').textContent =
            'BPM ' + s.bpm + ' · ' + asArray(s.diffs).map(function (d) { return d.name + ' ' + d.label; }).join(' / ') +
            ' → ' + s.target_pack_id;
          slist.appendChild(row);
        });
        if (ready.length > 60) {
          var more = document.createElement('div');
          more.style.cssText = 'font-size:11.5px;color:var(--ink-3);text-align:center;padding:4px;';
          more.textContent = '... 以及另外 ' + (ready.length - 60) + ' 首曲目';
          slist.appendChild(more);
        }
        sListWrap.appendChild(slist);
        body.appendChild(sListWrap);
      }
    }

    // Inline "+ New Custom Pack" form shown when user picks __create_new__
    newPackBox = document.createElement('div');
    newPackBox.className = 'card-block';
    newPackBox.hidden = true;
    newPackBox.innerHTML =
      '<div class="card-block-title">' + (currentLang === 'en' ? 'Create New Pack for Import' : '新建导入目标曲包') + '</div>' +
      '<div class="form-grid">' +
        '<div class="field"><label>Pack ID</label><input id="impNewPackId" placeholder="my_pack"></div>' +
        '<div class="field"><label>' + (currentLang === 'en' ? 'Pack Name' : '曲包名称') + '</label><input id="impNewPackName" placeholder="我的自制包"></div>' +
      '</div>';
    body.appendChild(newPackBox);
    if (targetSelectEl) {
      targetSelectEl.onchange = function () {
        newPackBox.hidden = (targetSelectEl.value !== '__create_new__');
      };
    }

    var cancelBtn = document.createElement('button');
    cancelBtn.type = 'button'; cancelBtn.className = 'btn btn-outline'; cancelBtn.textContent = t('cancel');
    cancelBtn.onclick = function () {
      sfx('back');
      invoke('import_cancel_plan', { plan_id: preview.plan_id }).catch(function () {});
      closeSheet();
    };

    var okBtn = document.createElement('button');
    okBtn.type = 'button'; okBtn.className = 'btn btn-primary';
    okBtn.textContent = currentLang === 'en'
      ? ('Confirm Import (' + ready.length + ')')
      : ('确认导入' + (ready.length > 1 ? (' (' + ready.length + ' 首)') : ''));
    okBtn.onclick = function () {
      sfx('pack_open');
      var selVal = targetSelectEl ? targetSelectEl.value : '__keep_planned__';
      var payload = { plan_id: preview.plan_id };
      if (selVal === '__create_new__') {
        var npId = ($('impNewPackId') && $('impNewPackId').value || '').trim();
        var npName = ($('impNewPackName') && $('impNewPackName').value || '').trim();
        if (!npId && !npName) { showToast(currentLang === 'en' ? 'Please enter pack name or ID' : '请填写新曲包名称或 ID'); return; }
        payload.create_pack = { id: npId || npName, name: npName || npId, section: 'custom' };
      } else {
        payload.target_pack_id = selVal;
      }
      pendingPreviewPlanId = null;
      closeSheet(true);
      invoke('import_commit_plan', payload).then(function (r) {
        if (r && r.message) showToast(r.message);
      }).catch(function (e) { showToast(e.message || e); });
    };
    foot.appendChild(cancelBtn);
    foot.appendChild(okBtn);
  }

  function openImportSheet() {
    openSheet('import', t('importTitle'), t('importSub'));
    var body = $('sheetBody');
    var dz = (snap && snap.dropzone) || { path: '', pending_count: 0 };

    var grid = document.createElement('div');
    grid.className = 'action-grid';
    [
      {
        title: t('pickZip'), sub: t('pickZipDesc'),
        run: function () { invoke('import_pick_zip', {}).then(function (r) { if (r && r.message) showToast(r.message); }).catch(function (e) { showToast(e.message || e); }); }
      },
      {
        title: t('pickDir'), sub: t('pickDirDesc'),
        run: function () { invoke('import_pick_dir', {}).then(function (r) { if (r && r.message) showToast(r.message); }).catch(function (e) { showToast(e.message || e); }); }
      },
      {
        title: t('scanDropzone'),
        sub: dz.pending_count > 0 ? (dz.pending_count + ' ' + t('dropzonePending')) : t('dropzoneEmpty'),
        run: function () { invoke('import_dropzone', {}).then(function (r) { if (r && r.message) showToast(r.message); }).catch(function (e) { showToast(e.message || e); }); }
      }
    ].forEach(function (a) {
      var tile = document.createElement('button');
      tile.type = 'button';
      tile.className = 'import-tile';
      tile.innerHTML = '<strong></strong><span></span>';
      tile.querySelector('strong').textContent = a.title;
      tile.querySelector('span').textContent = a.sub;
      tile.onclick = function () { sfx(); a.run(); };
      grid.appendChild(tile);
    });
    body.appendChild(grid);

    if (dz.path) {
      var dzBox = document.createElement('div');
      dzBox.className = 'mono-strip';
      dzBox.textContent = 'Dropzone: ' + dz.path;
      body.appendChild(dzBox);
    }

    var incBlock = document.createElement('div');
    incBlock.className = 'card-block';
    var q = (snap && snap.incomplete_queue) || [];
    var incTitle = document.createElement('div');
    incTitle.className = 'card-block-title';
    incTitle.textContent = t('incompleteTitle') + ' (' + q.length + ')';
    incBlock.appendChild(incTitle);

    if (!q.length) {
      var none = document.createElement('div');
      none.style.cssText = 'font-size:12px;color:var(--ink-3);';
      none.textContent = t('noIncomplete');
      incBlock.appendChild(none);
    } else {
      q.forEach(function (draft) {
        var card = document.createElement('div');
        card.className = 'item-row';
        card.style.flexDirection = 'column';
        card.style.alignItems = 'stretch';

        var top = document.createElement('div');
        top.style.cssText = 'display:flex;justify-content:space-between;align-items:center;gap:8px;';
        top.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
        top.querySelector('.item-row-title').textContent = draft.title || draft.id;
        top.querySelector('.item-row-sub').textContent = (draft.missing_required || []).join(' · ') || draft.id;

        var rmBtn = document.createElement('button');
        rmBtn.type = 'button';
        rmBtn.className = 'btn btn-danger btn-sm';
        rmBtn.textContent = t('discard');
        rmBtn.onclick = function () {
          invoke('discard_incomplete', { draft_index: draft.index }).then(function (r) {
            if (snap && r && r.incomplete_queue) snap.incomplete_queue = r.incomplete_queue;
            updateHeaderBadges();
            openImportSheet();
          }).catch(function (e) { showToast(e.message || e); });
        };
        top.appendChild(rmBtn);
        card.appendChild(top);

        var fg = document.createElement('div');
        fg.className = 'form-grid';
        fg.innerHTML =
          '<div class="field"><label>Title</label><input data-k="title"></div>' +
          '<div class="field"><label>Artist</label><input data-k="artist"></div>' +
          '<div class="field"><label>BPM</label><input data-k="bpm"></div>' +
          '<div class="field"><label>Assets</label><div style="display:flex;gap:5px;">' +
            '<button type="button" class="btn btn-soft btn-sm" data-pick="aff">' + (draft.has_aff ? '✓ .aff' : '+ .aff') + '</button>' +
            '<button type="button" class="btn btn-soft btn-sm" data-pick="audio">' + (draft.has_audio ? '✓ .ogg' : '+ .ogg') + '</button>' +
            '<button type="button" class="btn btn-soft btn-sm" data-pick="jacket">' + (draft.has_jacket ? '✓ img' : '+ img') + '</button>' +
          '</div></div>';
        fg.querySelector('[data-k="title"]').value = draft.title || '';
        fg.querySelector('[data-k="artist"]').value = draft.artist || '';
        fg.querySelector('[data-k="bpm"]').value = draft.bpm || '';
        fg.querySelectorAll('[data-pick]').forEach(function (pb) {
          pb.onclick = function () {
            var field = pb.getAttribute('data-pick');
            var mime = field === 'audio' ? 'audio/*' : (field === 'jacket' ? 'image/*' : '*/*');
            invoke('pick_incomplete_file', { draft_index: draft.index, field: field, mime: mime }).then(function (r) {
              if (snap && r && r.incomplete_queue) snap.incomplete_queue = r.incomplete_queue;
              openImportSheet();
            }).catch(function (e) { showToast(e.message || e); });
          };
        });
        card.appendChild(fg);

        var doneBtn = document.createElement('button');
        doneBtn.type = 'button';
        doneBtn.className = 'btn btn-primary btn-sm';
        doneBtn.textContent = t('completeImport');
        doneBtn.onclick = function () {
          invoke('complete_incomplete', {
            draft_index: draft.index,
            updates: {
              title: fg.querySelector('[data-k="title"]').value.trim(),
              artist: fg.querySelector('[data-k="artist"]').value.trim(),
              bpm: fg.querySelector('[data-k="bpm"]').value.trim()
            }
          }).then(function (r) {
            showToast((r && r.message) || 'Done');
            if (r && r.snapshot) applySnapshot(r.snapshot, true);
            openImportSheet();
          }).catch(function (e) { showToast(e.message || e); });
        };
        card.appendChild(doneBtn);
        incBlock.appendChild(card);
      });
    }
    body.appendChild(incBlock);
  }

  function openSongEditorSheet(detail) {
    var obj = JSON.parse(JSON.stringify(detail.editable_song_obj || {
      id: detail.id, set: detail.pack_id, title_localized: { en: detail.title },
      artist: detail.artist, bpm: detail.bpm, bpm_base: detail.bpm_base,
      side: detail.side, bg: detail.bg, audioPreview: detail.audio_preview,
      audioPreviewEnd: detail.audio_preview_end, difficulties: []
    }));
    var editDiff = detail.active_diff || 2;

    function getOrCreateDiff(rc) {
      obj.difficulties = obj.difficulties || [];
      for (var i = 0; i < obj.difficulties.length; i++) {
        if (Number(obj.difficulties[i].ratingClass) === rc) return obj.difficulties[i];
      }
      var created = { ratingClass: rc, rating: 0, ratingPlus: false, chartDesigner: '', jacketDesigner: '' };
      obj.difficulties.push(created);
      return created;
    }

    openSheet('song_editor', t('edit') + ' · ' + detail.title, detail.id);
    var body = $('sheetBody');
    var foot = $('sheetFoot');

    var metaBlock = document.createElement('div');
    metaBlock.className = 'card-block';
    metaBlock.innerHTML =
      '<div class="form-grid">' +
        '<div class="field"><label>Title (EN / Main)</label><input id="edTitleEn"></div>' +
        '<div class="field"><label>Title (zh-Hans)</label><input id="edTitleZh"></div>' +
        '<div class="field"><label>Artist</label><input id="edArtist"></div>' +
        '<div class="field"><label>BPM</label><input id="edBpm"></div>' +
        '<div class="field"><label>Side</label><select id="edSide"><option value="0">Light (0)</option><option value="1">Conflict (1)</option><option value="2">Colorless (2)</option><option value="3">Lephon (3)</option><option value="4">Konzetsu (4)</option></select></div>' +
        '<div class="field"><label>Background ID</label><input id="edBg"></div>' +
        '<div class="field"><label>Preview Start (ms)</label><input id="edPrevStart" type="number"></div>' +
        '<div class="field"><label>Preview End (ms)</label><input id="edPrevEnd" type="number"></div>' +
        '<div class="field full"><label>Tags (comma separated)</label><input id="edTags"></div>' +
      '</div>';
    body.appendChild(metaBlock);

    var tl = obj.title_localized || {};
    $('edTitleEn').value = tl.en || detail.title || '';
    $('edTitleZh').value = tl['zh-Hans'] || '';
    $('edArtist').value = obj.artist || '';
    $('edBpm').value = obj.bpm || '';
    $('edSide').value = String(Number(obj.side) || 0);
    $('edBg').value = obj.bg || 'base_light';
    $('edPrevStart').value = String(Number(obj.audioPreview) || 0);
    $('edPrevEnd').value = String(Number(obj.audioPreviewEnd) || 0);
    $('edTags').value = (detail.tags || []).join(', ');

    var diffBlock = document.createElement('div');
    diffBlock.className = 'card-block';
    body.appendChild(diffBlock);

    function renderDiffEditor() {
      diffBlock.innerHTML = '';
      var tabs = document.createElement('div');
      tabs.className = 'tabs-bar';
      DIFF_NAMES.forEach(function (nm, rc) {
        var b = document.createElement('button');
        b.type = 'button';
        b.className = rc === editDiff ? 'active' : '';
        b.textContent = nm;
        b.onclick = function () { sfx(); editDiff = rc; renderDiffEditor(); };
        tabs.appendChild(b);
      });
      diffBlock.appendChild(tabs);

      var dObj = getOrCreateDiff(editDiff);
      var fg = document.createElement('div');
      fg.className = 'form-grid';
      fg.innerHTML =
        '<div class="field"><label>Rating (0–13)</label><input id="edRating" type="number" min="0" max="13"></div>' +
        '<div class="field"><label>Rating Plus (+)</label><select id="edPlus"><option value="0">Off</option><option value="1">+ (Plus)</option></select></div>' +
        '<div class="field"><label>' + t('chartDesigner') + '</label><input id="edChartD"></div>' +
        '<div class="field"><label>' + t('jacketDesigner') + '</label><input id="edJacketD"></div>';
      diffBlock.appendChild(fg);

      var rIn = fg.querySelector('#edRating');
      var pSel = fg.querySelector('#edPlus');
      var cdIn = fg.querySelector('#edChartD');
      var jdIn = fg.querySelector('#edJacketD');
      rIn.value = String(Number(dObj.rating) || 0);
      pSel.value = dObj.ratingPlus ? '1' : '0';
      cdIn.value = dObj.chartDesigner || '';
      jdIn.value = dObj.jacketDesigner || '';
      rIn.oninput = function () { dObj.rating = Math.max(0, Math.min(13, parseInt(rIn.value, 10) || 0)); };
      pSel.onchange = function () { dObj.ratingPlus = pSel.value === '1'; };
      cdIn.oninput = function () { dObj.chartDesigner = cdIn.value.trim(); };
      jdIn.oninput = function () { dObj.jacketDesigner = jdIn.value.trim(); };

      var aRow = document.createElement('div');
      aRow.style.cssText = 'display:flex;gap:6px;flex-wrap:wrap;';
      [
        { label: 'Jacket', role: 'jacket', mime: 'image/*' },
        { label: 'Audio', role: 'audio', mime: 'audio/*' },
        { label: 'Preview', role: 'preview', mime: 'audio/*' },
        { label: 'BG', role: 'bg', mime: 'image/*' },
        { label: DIFF_NAMES[editDiff] + ' .aff', role: 'aff', mime: '*/*', rc: editDiff }
      ].forEach(function (asset) {
        var ab = document.createElement('button');
        ab.type = 'button';
        ab.className = 'btn btn-soft btn-sm';
        ab.textContent = '↻ ' + asset.label;
        ab.onclick = function () {
          invoke('patch_song_asset', { song_id: detail.id, role: asset.role, rating_class: asset.rc, mime: asset.mime })
            .then(function (r) { showToast((r && r.message) || 'Updated'); if (r && r.snapshot) applySnapshot(r.snapshot, true); })
            .catch(function (e) { showToast(e.message || e); });
        };
        aRow.appendChild(ab);
      });
      diffBlock.appendChild(aRow);
    }
    renderDiffEditor();

    var undoBtn = document.createElement('button');
    undoBtn.type = 'button'; undoBtn.className = 'btn btn-soft'; undoBtn.style.marginRight = 'auto'; undoBtn.textContent = t('undo');
    undoBtn.onclick = function () {
      invoke('undo_catalog', {}).then(function (r) { showToast((r && r.message) || t('undo')); if (r && r.snapshot) applySnapshot(r.snapshot, true); })
        .catch(function (e) { showToast(e.message || e); });
    };
    var cancelBtn = document.createElement('button');
    cancelBtn.type = 'button'; cancelBtn.className = 'btn btn-outline'; cancelBtn.textContent = t('cancel'); cancelBtn.onclick = closeSheet;
    var saveBtn = document.createElement('button');
    saveBtn.type = 'button'; saveBtn.className = 'btn btn-primary'; saveBtn.textContent = t('save');
    saveBtn.onclick = function () {
      obj.title_localized = obj.title_localized || {};
      var enVal = $('edTitleEn').value.trim();
      var zhVal = $('edTitleZh').value.trim();
      if (enVal) obj.title_localized.en = enVal;
      if (zhVal) obj.title_localized['zh-Hans'] = zhVal; else delete obj.title_localized['zh-Hans'];
      obj.artist = $('edArtist').value.trim();
      obj.bpm = $('edBpm').value.trim() || '120';
      var bm = obj.bpm.match(/(\d+(?:\.\d+)?)/);
      if (bm) obj.bpm_base = parseFloat(bm[1]);
      obj.side = parseInt($('edSide').value, 10) || 0;
      obj.bg = $('edBg').value.trim() || 'base_light';
      obj.audioPreview = parseInt($('edPrevStart').value, 10) || 0;
      obj.audioPreviewEnd = parseInt($('edPrevEnd').value, 10) || 0;
      var tags = $('edTags').value.split(',').map(function (x) { return x.trim(); }).filter(Boolean);
      invoke('save_song', { song_id: detail.id, song_obj: obj, tags: tags }).then(function (r) {
        showToast((r && r.message) || t('save'));
        closeSheet();
        if (r && r.snapshot) applySnapshot(r.snapshot, true);
        selectSong(detail.id, editDiff, false);
      }).catch(function (e) { showToast(e.message || e); });
    };
    foot.appendChild(undoBtn); foot.appendChild(cancelBtn); foot.appendChild(saveBtn);
  }

  function openPackEditorSheet(pack, isNew) {
    var obj = isNew
      ? { id: '', name_localized: { en: '' }, description_localized: { en: '' }, section: 'custom' }
      : JSON.parse(JSON.stringify((pack && pack.editable_pack_obj) || {
          id: pack.id, name_localized: { en: pack.name }, description_localized: { en: pack.description || '' }, section: pack.section || 'custom'
        }));

    openSheet('pack_editor', isNew ? t('newPack') : (t('editPack') + ' · ' + pack.name), isNew ? '' : pack.id);
    var body = $('sheetBody');
    var foot = $('sheetFoot');

    var editableSecs = getEditablePackSections();
    var secOptsHtml = editableSecs.map(function (s) {
      var safeVal = String(s.id).replace(/"/g, '&quot;');
      var safeLbl = String(s.label).replace(/</g, '&lt;') + (s.custom ? (currentLang === 'en' ? ' [Custom Tab]' : ' [自定义分类]') : '');
      return '<option value="' + safeVal + '">' + safeLbl + '</option>';
    }).join('');

    var block = document.createElement('div');
    block.className = 'card-block';
    block.innerHTML =
      '<div class="form-grid">' +
        (isNew ? '<div class="field full"><label>Pack ID (a-z, 0-9, _)</label><input id="pkId" placeholder="my_custom_pack"></div>' : '') +
        '<div class="field"><label>Name (EN / Main)</label><input id="pkNameEn"></div>' +
        '<div class="field"><label>Name (zh-Hans)</label><input id="pkNameZh"></div>' +
        '<div class="field full"><label>Description</label><input id="pkDesc"></div>' +
        '<div class="field full"><label>' + (currentLang === 'en' ? 'Section' : '曲包分区') + '</label><select id="pkSection">' +
          secOptsHtml +
        '</select></div>' +
      '</div>';
    body.appendChild(block);

    var nl = obj.name_localized || {};
    var dl = obj.description_localized || {};
    $('pkNameEn').value = nl.en || (pack && pack.name) || '';
    $('pkNameZh').value = nl['zh-Hans'] || '';
    $('pkDesc').value = dl['zh-Hans'] || dl.en || '';
    var hasCurSec = editableSecs.some(function (x) { return x.id === obj.section; });
    var activeSecEditable = (isNew && activeSection !== 'all' && activeSection !== 'hidden' && editableSecs.some(function (x) { return x.id === activeSection; }));
    $('pkSection').value = activeSecEditable ? activeSection : (hasCurSec ? obj.section : (isNew ? 'custom' : 'arcaea'));

    if (!isNew && pack) {
      var extra = document.createElement('div');
      extra.className = 'card-block';
      var covBtn = document.createElement('button');
      covBtn.type = 'button'; covBtn.className = 'btn btn-soft';
      covBtn.textContent = '↻ ' + (currentLang === 'en' ? 'Replace Pack Cover Image' : '更换曲包封面图片');
      covBtn.onclick = function () {
        invoke('patch_pack_cover', { pack_id: pack.id }).then(function (r) {
          showToast((r && r.message) || 'Updated');
          if (r && r.snapshot) applySnapshot(r.snapshot, true);
        }).catch(function (e) { showToast(e.message || e); });
      };
      extra.appendChild(covBtn);

      var delRow = document.createElement('div');
      delRow.style.cssText = 'display:flex;gap:8px;flex-wrap:wrap;';
      var dMove = document.createElement('button');
      dMove.type = 'button'; dMove.className = 'btn btn-danger'; dMove.style.flex = '1';
      dMove.textContent = currentLang === 'en' ? 'Delete Pack (Move Songs)' : '删除曲包（曲目迁至默认包）';
      dMove.onclick = function () {
        if (!dMove.dataset.armed) { dMove.dataset.armed = '1'; dMove.className = 'btn btn-danger-solid'; dMove.textContent = t('confirmDel'); return; }
        invoke('delete_pack', { pack_id: pack.id, policy: 'reassign' }).then(function (r) {
          showToast((r && r.message) || 'Deleted'); closeSheet();
          if (r && r.snapshot) applySnapshot(r.snapshot, true);
          setView('packs');
        }).catch(function (e) { showToast(e.message || e); });
      };
      var dCasc = document.createElement('button');
      dCasc.type = 'button'; dCasc.className = 'btn btn-danger'; dCasc.style.flex = '1';
      dCasc.textContent = currentLang === 'en' ? 'Delete Pack + All Songs' : '级联删除曲包与全部曲目';
      dCasc.onclick = function () {
        if (!dCasc.dataset.armed) { dCasc.dataset.armed = '1'; dCasc.className = 'btn btn-danger-solid'; dCasc.textContent = t('confirmDel'); return; }
        invoke('delete_pack', { pack_id: pack.id, policy: 'cascade' }).then(function (r) {
          showToast((r && r.message) || 'Deleted'); closeSheet();
          if (r && r.snapshot) applySnapshot(r.snapshot, true);
          setView('packs');
        }).catch(function (e) { showToast(e.message || e); });
      };
      delRow.appendChild(dMove); delRow.appendChild(dCasc);
      extra.appendChild(delRow);
      body.appendChild(extra);
    }

    var cancelBtn = document.createElement('button');
    cancelBtn.type = 'button'; cancelBtn.className = 'btn btn-outline'; cancelBtn.textContent = t('cancel'); cancelBtn.onclick = closeSheet;
    var saveBtn = document.createElement('button');
    saveBtn.type = 'button'; saveBtn.className = 'btn btn-primary'; saveBtn.textContent = t('save');
    saveBtn.onclick = function () {
      var pid = isNew ? $('pkId').value.trim() : pack.id;
      var enN = $('pkNameEn').value.trim();
      var zhN = $('pkNameZh').value.trim();
      var descV = $('pkDesc').value.trim();
      obj.id = pid;
      obj.name_localized = obj.name_localized || {};
      obj.name_localized.en = enN || zhN || pid;
      if (zhN) obj.name_localized['zh-Hans'] = zhN; else delete obj.name_localized['zh-Hans'];
      obj.description_localized = { en: descV, 'zh-Hans': descV };
      obj.section = $('pkSection').value;
      invoke('save_pack', { is_new: isNew, pack_id: pid, pack_obj: obj }).then(function (r) {
        showToast((r && r.message) || t('save'));
        closeSheet();
        if (r && r.snapshot) applySnapshot(r.snapshot, true);
      }).catch(function (e) { showToast(e.message || e); });
    };
    foot.appendChild(cancelBtn); foot.appendChild(saveBtn);
  }

  function openMovePackSheet(detail) {
    openSheet('move_pack', t('move') + ' · ' + detail.title, detail.id);
    var body = $('sheetBody');
    (snap && snap.packs || []).filter(function (p) { return p.is_custom && !p.is_virtual; }).forEach(function (cp) {
      var row = document.createElement('button');
      row.type = 'button';
      row.className = 'toggle-tile' + (cp.id === detail.pack_id ? ' on' : '');
      row.innerHTML = '<span></span><span style="font-size:11px;color:var(--ink-3)"></span>';
      row.querySelector('span:first-child').textContent = cp.name;
      row.querySelector('span:last-child').textContent = cp.id;
      row.onclick = function () {
        sfx();
        invoke('move_song', { song_id: detail.id, target_pack_id: cp.id }).then(function (r) {
          showToast((r && r.message) || 'Moved'); closeSheet();
          if (r && r.snapshot) applySnapshot(r.snapshot, true);
          selectSong(detail.id, detail.active_diff, false);
        }).catch(function (e) { showToast(e.message || e); });
      };
      body.appendChild(row);
    });
  }

  function openVisibilitySheet() {
    openSheet('visibility', t('visibilityTitle'), t('visibilitySub'));
    var body = $('sheetBody');
    var foot = $('sheetFoot');
    var filterVal = '';

    var search = document.createElement('input');
    search.type = 'search';
    search.placeholder = t('searchPlaceholder');
    search.style.cssText = 'height:34px;padding:0 12px;border-radius:8px;border:1px solid var(--line);background:var(--glass-solid);outline:none;';
    body.appendChild(search);

    var grid = document.createElement('div');
    grid.className = 'switch-grid';
    body.appendChild(grid);

    function renderList() {
      grid.innerHTML = '';
      var q = filterVal.trim().toLowerCase();
      (snap && snap.packs || []).filter(function (p) {
        if (p.is_virtual || p.is_custom) return false;
        if (!q) return true;
        return (p.name || '').toLowerCase().indexOf(q) >= 0 || p.id.toLowerCase().indexOf(q) >= 0;
      }).forEach(function (p) {
        var btn = document.createElement('button');
        btn.type = 'button';
        btn.className = 'toggle-tile' + (!p.is_hidden ? ' on' : '');
        btn.innerHTML = '<span style="min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;"></span><span class="pill-switch"></span>';
        btn.querySelector('span:first-child').textContent = p.name + ' (' + (p.song_count || 0) + ')';
        btn.onclick = function () {
          sfx();
          invoke('set_pack_hidden', { pack_id: p.id, hidden: !p.is_hidden }).then(function (r) {
            if (r && r.snapshot) applySnapshot(r.snapshot, true);
            renderList();
          }).catch(function (e) { showToast(e.message || e); });
        };
        grid.appendChild(btn);
      });
    }
    search.oninput = function () { filterVal = search.value; renderList(); };
    renderList();

    var restoreBtn = document.createElement('button');
    restoreBtn.type = 'button'; restoreBtn.className = 'btn btn-soft'; restoreBtn.textContent = t('restoreAll');
    restoreBtn.onclick = function () {
      sfx();
      invoke('restore_all_hidden_packs', {}).then(function (r) {
        if (r && r.message) showToast(r.message);
        if (r && r.snapshot) applySnapshot(r.snapshot, true);
        renderList();
      }).catch(function (e) { showToast(e.message || e); });
    };
    foot.appendChild(restoreBtn);
  }

  function openToolsSheet(initialTab) {
    var tab = initialTab || 'settings';
    openSheet('tools', t('toolsTitle'), t('toolsSub'));
    var sheet = $('overlaySheet');
    var body = $('sheetBody');
    // Pin tabsBar directly beneath .sheet-head outside scrollable #sheetBody so it NEVER squishes or disappears!
    var tabsBar = document.createElement('div');
    tabsBar.className = 'tabs-bar tabs-bar-pinned';
    sheet.insertBefore(tabsBar, body);
    var content = document.createElement('div');
    content.style.cssText = 'display:flex;flex-direction:column;gap:10px;';
    body.appendChild(content);

    var ext = (snap && snap.extensions) || {};
    var tabDefs = [{ id: 'settings', label: t('tabSettings') }];
    if (ext.modes && ext.modes.installed) tabDefs.push({ id: 'ext_modes', label: t('tabModes') });
    if (ext.partners && ext.partners.installed) tabDefs.push({ id: 'ext_partners', label: t('tabPartners') });
    if (ext.replay && ext.replay.installed) tabDefs.push({ id: 'ext_replay', label: t('tabReplay') });
    if ((ext.world && ext.world.installed) || (ext.story && ext.story.installed)) tabDefs.push({ id: 'ext_world', label: t('tabWorld') });
    tabDefs.push({ id: 'status', label: t('tabStatus') });

    function syncDockFromExtResp(r) {
      if (snap && r && Array.isArray(r.dock_items)) {
        snap.dock_items = r.dock_items;
        renderPackModDock();
        if (currentView === 'songs') renderDetail();
      }
    }

    function drawTabs() {
      tabsBar.innerHTML = '';
      tabDefs.forEach(function (td) {
        var b = document.createElement('button');
        b.type = 'button'; b.className = td.id === tab ? 'active' : ''; b.textContent = td.label;
        b.onclick = function () { sfx(); tab = td.id; drawTabs(); renderTab(); };
        tabsBar.appendChild(b);
      });
    }

    function renderTab() {
      content.innerHTML = '';
      if (tab === 'settings') {
        var extDock = asArray(snap && snap.dock_items).filter(function (x) { return x.is_external; });
        if (extDock.length) {
          var db = document.createElement('div');
          db.className = 'card-block';
          db.innerHTML = '<div class="card-block-title">Mod Shortcuts</div>';
          var rowWrap = document.createElement('div');
          rowWrap.style.cssText = 'display:flex;gap:6px;flex-wrap:wrap;';
          extDock.forEach(function (it) {
            var b = document.createElement('button');
            b.type = 'button'; b.className = 'btn btn-soft btn-sm'; b.textContent = it.title;
            b.onclick = function () { invoke('invoke_dock', { id: it.id }).catch(function (e) { showToast(e.message || e); }); };
            rowWrap.appendChild(b);
          });
          db.appendChild(rowWrap);
          content.appendChild(db);
        }
        invoke('get_mod_settings_list', {}).then(function (res) {
          asArray(res && res.mods).forEach(function (m) {
            var row = document.createElement('div');
            row.className = 'item-row';
            row.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
            row.querySelector('.item-row-title').textContent = m.name;
            row.querySelector('.item-row-sub').textContent = m.id + (m.version ? (' · v' + m.version) : '');
            if (m.has_cfg) {
              var b = document.createElement('button');
              b.type = 'button'; b.className = m.is_self ? 'btn btn-primary btn-sm' : 'btn btn-soft btn-sm';
              b.textContent = currentLang === 'en' ? 'Configure' : '配置';
              b.onclick = function () { invoke('open_mod_config', { mod_id: m.id, name: m.name }).catch(function (e) { showToast(e.message || e); }); };
              row.appendChild(b);
            }
            content.appendChild(row);
          });
        }).catch(function (e) { showToast(e.message || e); });
      } else if (tab === 'ext_modes') {
        invoke('get_ext_panel', { kind: 'ext_modes' }).then(function (p) {
          if (tab !== 'ext_modes') return;
          var mods = asArray(p && p.modifiers);
          var tileById = {};
          var modStateById = {};

          var g = document.createElement('div'); g.className = 'switch-grid';
          mods.forEach(function (m) {
            modStateById[m.id] = !!m.enabled;
            var tile = document.createElement('button');
            tile.type = 'button';
            tile.className = 'toggle-tile' + (m.enabled ? ' on' : '');
            var desc = getModifierDesc(m);
            tile.innerHTML = '<div class="mod-tile-meta"><span></span>' + (desc ? '<span class="mod-tile-sub"></span>' : '') + '</div><span class="pill-switch"></span>';
            tile.querySelector('.mod-tile-meta span:first-child').textContent = getModifierLabel(m);
            if (desc) tile.querySelector('.mod-tile-sub').textContent = desc;
            tileById[m.id] = tile;

            tile.onclick = function () {
              var wantOn = !modStateById[m.id];
              sfx('tap');
              invoke('ext_action', { kind: 'ext_modes', action: 'toggle_modifier', id: m.id, enabled: wantOn }).then(function (r) {
                var updated = asArray(r && r.panel && r.panel.modifiers);
                updated.forEach(function (um) {
                  modStateById[um.id] = !!um.enabled;
                  if (tileById[um.id]) tileById[um.id].classList.toggle('on', !!um.enabled);
                });
                var replaced = asArray(r && r.disabled_conflicts);
                if (replaced.length) {
                  var repNames = replaced.map(function (cid) { return getModifierLabel({ id: cid, name: cid }); }).join('、');
                  showToast(currentLang === 'en'
                    ? ('Switched on (replaced conflicting: ' + repNames + ')')
                    : ('已开启（自动关闭互斥玩法：' + repNames + '）'));
                }
                syncDockFromExtResp(r);
              }).catch(function (err) {
                sfx('error');
                showToast((err && err.message) || err);
              });
            };
            g.appendChild(tile);
          });
          content.appendChild(g);

          var actBar = document.createElement('div');
          actBar.style.cssText = 'display:flex;gap:8px;justify-content:flex-end;';
          var clearBtn = document.createElement('button');
          clearBtn.type = 'button'; clearBtn.className = 'btn btn-soft btn-sm';
          clearBtn.textContent = currentLang === 'en' ? 'Clear All' : '一键关闭全部玩法';
          clearBtn.onclick = function () {
            sfx('back');
            invoke('ext_action', { kind: 'ext_modes', action: 'clear_modifiers' }).then(function (r) {
              asArray(r && r.panel && r.panel.modifiers).forEach(function (um) {
                modStateById[um.id] = !!um.enabled;
                if (tileById[um.id]) tileById[um.id].classList.toggle('on', !!um.enabled);
              });
              if (r && r.message) showToast(r.message);
              syncDockFromExtResp(r);
            }).catch(function (err) { showToast((err && err.message) || err); });
          };
          actBar.appendChild(clearBtn);
          content.appendChild(actBar);

          asArray(p && p.courses).forEach(function (c) {
            var row = document.createElement('div'); row.className = 'item-row';
            row.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div></div>';
            row.querySelector('.item-row-title').textContent = c.name;
            var b = document.createElement('button'); b.type = 'button'; b.className = 'btn btn-primary btn-sm'; b.textContent = t('play');
            b.onclick = function () { invoke('ext_action', { kind: 'ext_modes', action: 'start_course', id: c.id }).catch(function (e) { showToast(e.message || e); }); };
            row.appendChild(b); content.appendChild(row);
          });
        }).catch(function (e) { showToast(e.message || e); });
      } else if (tab === 'ext_partners') {
        invoke('get_ext_panel', { kind: 'ext_partners' }).then(function (p) {
          if (tab !== 'ext_partners') return;
          var partnerRows = {};
          var applyPartnerPanel = function (r) {
            asArray(r && r.panel && r.panel.partners).forEach(function (pt) {
              if (partnerRows[pt.id]) partnerRows[pt.id].classList.toggle('on', !!pt.selected);
            });
            if (r && r.message) showToast(r.message);
            syncDockFromExtResp(r);
          };
          var reset = document.createElement('button'); reset.type = 'button'; reset.className = 'btn btn-soft btn-sm';
          reset.textContent = currentLang === 'en' ? 'Use Vanilla Partner' : '切回原版搭档';
          reset.onclick = function () {
            sfx('tap');
            invoke('ext_action', { kind: 'ext_partners', action: 'select_partner', id: '' }).then(applyPartnerPanel).catch(function (e) { showToast(e.message || e); });
          };
          content.appendChild(reset);
          asArray(p && p.partners).forEach(function (pt) {
            var row = document.createElement('button'); row.type = 'button'; row.className = 'toggle-tile' + (pt.selected ? ' on' : '');
            row.innerHTML = '<span></span><span class="pill-switch"></span>';
            row.querySelector('span:first-child').textContent = pt.name + ' (' + pt.id + ')';
            partnerRows[pt.id] = row;
            row.onclick = function () {
              sfx('tap');
              invoke('ext_action', { kind: 'ext_partners', action: 'select_partner', id: pt.id }).then(applyPartnerPanel).catch(function (e) { showToast(e.message || e); });
            };
            content.appendChild(row);
          });
        }).catch(function (e) { showToast(e.message || e); });
      } else if (tab === 'ext_replay') {
        invoke('get_ext_panel', { kind: 'ext_replay' }).then(function (p) {
          if (tab !== 'ext_replay') return;
          var autoRecOn = !!(p && p.auto_record);
          var ar = document.createElement('button'); ar.type = 'button'; ar.className = 'toggle-tile' + (autoRecOn ? ' on' : '');
          ar.innerHTML = '<span>' + (currentLang === 'en' ? 'Auto-Record Replays' : '自动录制回放') + '</span><span class="pill-switch"></span>';
          ar.onclick = function () {
            sfx('tap');
            invoke('ext_action', { kind: 'ext_replay', action: 'set_auto_record', enabled: !autoRecOn }).then(function (r) {
              autoRecOn = !!(r && r.panel ? r.panel.auto_record : !autoRecOn);
              ar.classList.toggle('on', autoRecOn);
              if (r && r.message) showToast(r.message);
              syncDockFromExtResp(r);
            }).catch(function (e) { showToast(e.message || e); });
          };
          content.appendChild(ar);
          asArray(p && p.replays).forEach(function (r) {
            var row = document.createElement('div'); row.className = 'item-row';
            row.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
            row.querySelector('.item-row-title').textContent = r.song_id + ' [' + r.diff_name + ']';
            row.querySelector('.item-row-sub').textContent = r.score_text;
            var pb = document.createElement('button'); pb.type = 'button'; pb.className = 'btn btn-primary btn-sm'; pb.textContent = t('play');
            pb.onclick = function () { invoke('ext_action', { kind: 'ext_replay', action: 'play_replay', id: r.id, song_id: r.song_id, diff: r.diff }).catch(function (e) { showToast(e.message || e); }); };
            row.appendChild(pb); content.appendChild(row);
          });
        }).catch(function (e) { showToast(e.message || e); });
      } else if (tab === 'ext_world') {
        invoke('get_ext_panel', { kind: 'ext_world' }).then(function (p) {
          if (tab !== 'ext_world') return;
          [['World Mode', p.world, 'open_world_config'], ['Story', p.story, 'open_story_config']].forEach(function (pair) {
            var row = document.createElement('div'); row.className = 'item-row';
            row.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
            row.querySelector('.item-row-title').textContent = pair[0];
            row.querySelector('.item-row-sub').textContent = (pair[1] && pair[1].summary) || '';
            if (pair[1] && pair[1].installed) {
              var b = document.createElement('button'); b.type = 'button'; b.className = 'btn btn-soft btn-sm'; b.textContent = currentLang === 'en' ? 'Configure' : '配置';
              b.onclick = function () { invoke('ext_action', { kind: 'ext_world', action: pair[2] }).catch(function (e) { showToast(e.message || e); }); };
              row.appendChild(b);
            }
            content.appendChild(row);
          });
        }).catch(function (e) { showToast(e.message || e); });
      } else if (tab === 'status') {
        var st = (snap && snap.stats) || {};
        var ls = (snap && snap.live_status) || {};
        var m4 = document.createElement('div'); m4.className = 'metric-4';
        [
          [t('allSongs'), st.total_songs != null ? st.total_songs : (ls.live_song_count || 0)],
          [t('customSongs'), st.custom_songs != null ? st.custom_songs : (ls.active_custom_songs || 0)],
          [t('packsUnit'), st.total_packs != null ? st.total_packs : (ls.live_pack_count || 0)],
          ['Rev', '#' + (ls.revision || 0)]
        ].forEach(function (pair) {
          var c = document.createElement('div'); c.className = 'stat-cell';
          c.innerHTML = '<div class="stat-k"></div><div class="stat-v"></div>';
          c.querySelector('.stat-k').textContent = pair[0]; c.querySelector('.stat-v').textContent = String(pair[1]);
          m4.appendChild(c);
        });
        content.appendChild(m4);

        var conflicts = asArray(snap && snap.conflicts);
        var cBlock = document.createElement('div'); cBlock.className = 'card-block';
        cBlock.innerHTML = '<div class="card-block-title">' + (currentLang === 'en' ? 'Diagnostics' : '运行诊断') + ' (' + conflicts.length + ')</div>';
        if (!conflicts.length) {
          var okDiv = document.createElement('div'); okDiv.style.cssText = 'font-size:12px;color:var(--ok);font-weight:700;';
          okDiv.textContent = currentLang === 'en' ? 'All checks clean.' : '运行正常，未检测到 Mod 冲突。';
          cBlock.appendChild(okDiv);
        } else {
          conflicts.forEach(function (c) {
            var r = document.createElement('div'); r.className = 'item-row';
            r.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
            r.querySelector('.item-row-title').textContent = c.source; r.querySelector('.item-row-sub').textContent = c.message;
            cBlock.appendChild(r);
          });
        }
        var dActs = document.createElement('div'); dActs.style.cssText = 'display:flex;gap:8px;flex-wrap:wrap;';
        var rescan = document.createElement('button'); rescan.type = 'button'; rescan.className = 'btn btn-soft btn-sm';
        rescan.textContent = currentLang === 'en' ? 'Re-scan' : '重新扫描';
        rescan.onclick = function () { invoke('rescan_conflicts', {}).then(function (r) { if (r && r.snapshot) applySnapshot(r.snapshot, true); renderTab(); }); };
        var colChk = document.createElement('button'); colChk.type = 'button'; colChk.className = 'btn btn-soft btn-sm';
        colChk.textContent = currentLang === 'en' ? 'Check ID Collisions' : '检查 ID 碰撞';
        colChk.onclick = function () { invoke('check_official_collisions', {}).then(function (r) { if (r && r.message) showToast(r.message); }).catch(function (e) { showToast(e.message || e); }); };
        dActs.appendChild(rescan); dActs.appendChild(colChk);
        if (ext.diagnostics && ext.diagnostics.installed) {
          var exp = document.createElement('button'); exp.type = 'button'; exp.className = 'btn btn-outline btn-sm';
          exp.textContent = currentLang === 'en' ? 'Export Logs' : '导出日志';
          exp.onclick = function () { invoke('ext_action', { kind: 'ext_diag', action: 'export_logs' }).then(function (r) { if (r && r.message) showToast(r.message); }); };
          dActs.appendChild(exp);
        }
        cBlock.appendChild(dActs);
        content.appendChild(cBlock);

        var sfxCard = document.createElement('div'); sfxCard.className = 'item-row';
        sfxCard.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
        sfxCard.querySelector('.item-row-title').textContent = currentLang === 'en' ? 'UI Sound Effects' : '界面按键音效';
        sfxCard.querySelector('.item-row-sub').textContent = currentLang === 'en'
          ? 'Auto uses warm crystal synth UI chimes'
          : '自动模式：界面操作使用晶莹合成音效，不干扰原版乐曲启动音效';
        var sfxBtn = document.createElement('button'); sfxBtn.type = 'button'; sfxBtn.className = 'btn btn-soft btn-sm';
        var sfxLabels = {
          auto: currentLang === 'en' ? 'Auto (Crystal)' : '自动（推荐）',
          crystal: currentLang === 'en' ? 'Crystal Synth' : '纯晶莹音效',
          native: currentLang === 'en' ? 'Native SFX' : '原版音效',
          off: currentLang === 'en' ? 'Off' : '关闭'
        };
        sfxBtn.textContent = sfxLabels[webSfxMode] || sfxLabels.auto;
        sfxBtn.onclick = function () {
          var order = ['auto', 'crystal', 'native', 'off'];
          webSfxMode = order[(order.indexOf(webSfxMode) + 1) % order.length];
          sfxBtn.textContent = sfxLabels[webSfxMode];
          schedulePrefSync();
          sfx('diff', { rc: 2 });
        };
        sfxCard.appendChild(sfxBtn);
        content.appendChild(sfxCard);

        // Adjustable UI SFX Volume Slider
        var volCard = document.createElement('div'); volCard.className = 'item-row';
        volCard.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
        volCard.querySelector('.item-row-title').textContent = t('sfxVolume');
        volCard.querySelector('.item-row-sub').textContent = t('sfxVolumeSub');
        var volWrap = document.createElement('div'); volWrap.className = 'sfx-slider-row';
        var volRange = document.createElement('input');
        volRange.type = 'range'; volRange.min = '0'; volRange.max = '100'; volRange.step = '5';
        volRange.className = 'sfx-range';
        volRange.value = String(webSfxVolume);
        var volVal = document.createElement('span'); volVal.className = 'sfx-vol-val';
        volVal.textContent = String(webSfxVolume) + '%';
        volRange.oninput = function () {
          webSfxVolume = Math.max(0, Math.min(100, Number(volRange.value) || 0));
          volVal.textContent = String(webSfxVolume) + '%';
          applySfxVolumeGain();
        };
        volRange.onchange = function () {
          schedulePrefSync();
          sfx('diff', { rc: 2 });
        };
        volWrap.appendChild(volRange);
        volWrap.appendChild(volVal);
        volCard.appendChild(volWrap);
        content.appendChild(volCard);

        // Top Section Category Tabs Manager Entry (Feature #17: Add / Rename / Hide / Delete Custom)
        var secMgrCard = document.createElement('div'); secMgrCard.className = 'item-row';
        secMgrCard.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
        secMgrCard.querySelector('.item-row-title').textContent = t('sectionMgrTitle');
        secMgrCard.querySelector('.item-row-sub').textContent = t('sectionMgrSub');
        var secMgrBtn = document.createElement('button'); secMgrBtn.type = 'button'; secMgrBtn.className = 'btn btn-primary btn-sm';
        secMgrBtn.textContent = t('sectionMgrBtn');
        secMgrBtn.onclick = function () { sfx('modal'); openSectionTabsManagerSheet(); };
        secMgrCard.appendChild(secMgrBtn);
        content.appendChild(secMgrCard);

        // Quick Dock Customize Entry
        var dockCfgCard = document.createElement('div'); dockCfgCard.className = 'item-row';
        dockCfgCard.innerHTML = '<div class="item-row-info"><div class="item-row-title"></div><div class="item-row-sub"></div></div>';
        dockCfgCard.querySelector('.item-row-title').textContent = t('dockCustomizeTitle');
        dockCfgCard.querySelector('.item-row-sub').textContent = t('dockCustomizeSub');
        var dockCfgBtn = document.createElement('button'); dockCfgBtn.type = 'button'; dockCfgBtn.className = 'btn btn-primary btn-sm';
        dockCfgBtn.textContent = t('dockCustomize');
        dockCfgBtn.onclick = function () { sfx('modal'); openDockConfigSheet(); };
        dockCfgCard.appendChild(dockCfgBtn);
        content.appendChild(dockCfgCard);

        // Customizable Topbar & Interface Strip Visibility Toggles
        var tbBlock = document.createElement('div'); tbBlock.className = 'card-block';
        tbBlock.innerHTML = '<div class="card-block-title"></div><div style="font-size:11.5px;color:var(--ink-3);margin-top:-2px;"></div>';
        tbBlock.querySelector('.card-block-title').textContent = t('topbarTitle');
        tbBlock.querySelector('div:nth-child(2)').textContent = t('topbarSub');
        var tbGrid = document.createElement('div'); tbGrid.className = 'switch-grid';
        [
          { key: 'section_tabs', zh: '显示顶部分类栏', en: 'Show Section Bar' },
          { key: 'quick_strip', zh: '快捷合集卡片', en: 'Quick Collections' },
          { key: 'song_filters', zh: '选曲排序/筛选条', en: 'Track Filters' },
          { key: 'search', zh: '顶部搜索按钮', en: 'Search Button' },
          { key: 'import_btn', zh: '顶部导入按钮', en: 'Import Button' },
          { key: 'theme_btn', zh: '浅/深色切换键', en: 'Theme Toggle' },
          { key: 'lang_btn', zh: '中/英文切换键', en: 'Language Toggle' },
          { key: 'vanilla_btn', zh: '原版选曲入口', en: 'Vanilla Button' },
          { key: 'pack_mod_dock', zh: '曲包页快捷拓展栏', en: 'Pack Quick Dock' },
          { key: 'song_mod_dock', zh: '选曲页快捷拓展栏', en: 'Stage Quick Dock' }
        ].forEach(function (item) {
          var isOn = topbarPrefs[item.key] !== false;
          var tile = document.createElement('button');
          tile.type = 'button';
          tile.className = 'toggle-tile' + (isOn ? ' on' : '');
          tile.innerHTML = '<span></span><span class="pill-switch"></span>';
          tile.querySelector('span:first-child').textContent = currentLang === 'en' ? item.en : item.zh;
          tile.onclick = function () {
            sfx();
            topbarPrefs[item.key] = !(topbarPrefs[item.key] !== false);
            tile.classList.toggle('on', topbarPrefs[item.key] !== false);
            applyTopbarPrefs();
            renderPackModDock();
            if (currentView === 'songs') renderDetail(true);
            schedulePrefSync();
          };
          tbGrid.appendChild(tile);
        });
        tbBlock.appendChild(tbGrid);
        content.appendChild(tbBlock);
      }
    }

    drawTabs();
    renderTab();
  }

  /* ==========================================================================
     Wire HUD Controls & Navigation
     ========================================================================== */
  $('btnBackPacks').onclick = function () {
    sfx('back');
    if (searchQuery) {
      searchQuery = '';
      $('searchInput').value = '';
      $('searchClear').hidden = true;
      $('hudSearch').classList.remove('open');
      schedulePrefSync();
    }
    setView('packs', 'back');
  };

  $('btnSearchToggle').onclick = function () {
    var box = $('hudSearch');
    var willOpen = !box.classList.contains('open');
    box.classList.toggle('open', willOpen);
    if (willOpen) $('searchInput').focus();
  };

  $('searchInput').oninput = function (e) {
    searchQuery = e.target.value || '';
    $('searchClear').hidden = !searchQuery;
    schedulePrefSync();
    if (searchQuery.trim() && currentView !== 'songs') setView('songs');
    else if (currentView === 'songs') renderSongsView();
  };

  $('searchClear').onclick = function () {
    searchQuery = '';
    $('searchInput').value = '';
    $('searchClear').hidden = true;
    schedulePrefSync();
    if (currentView === 'songs') renderSongsView();
  };

  $('btnSortCycle').onclick = function () {
    sfx();
    sortKey = SORT_KEYS[(SORT_KEYS.indexOf(sortKey) + 1) % SORT_KEYS.length];
    updateSongFilterPills();
    schedulePrefSync();
    renderSongsView();
  };

  $('btnSortDir').onclick = function () {
    sfx();
    sortAsc = !sortAsc;
    updateSongFilterPills();
    schedulePrefSync();
    renderSongsView();
  };

  $('btnSideCycle').onclick = function () {
    sfx();
    var maxSide = SIDE_LABELS.length - 1;
    asArray(snap && snap.songs).forEach(function (s) {
      if (typeof s.side === 'number' && s.side > maxSide) maxSide = s.side;
    });
    sideFilter = sideFilter >= maxSide ? -1 : sideFilter + 1;
    updateSongFilterPills();
    schedulePrefSync();
    renderSongsView();
  };

  $('btnRatingCycle').onclick = function () {
    sfx();
    ratingPresetIdx = (ratingPresetIdx + 1) % RATING_PRESETS.length;
    updateSongFilterPills();
    schedulePrefSync();
    renderSongsView();
  };

  $('btnRandom').onclick = function () {
    sfx();
    var list = getFilteredSongs();
    if (!list.length) { showToast(t('noMatchSongs')); return; }
    var pick = list[Math.floor(Math.random() * list.length)];
    selectSong(pick.id, null, true);
    if (window.innerWidth <= 640) setSubtab('detail');
    var row = $('songList').querySelector('[data-song-id="' + pick.id.replace(/"/g, '\\"') + '"]');
    if (row && row.scrollIntoView) row.scrollIntoView({ block: 'center', behavior: 'smooth' });
  };

  $('btnImport').onclick = function () { sfx('modal'); openImportSheet(); };
  $('btnBackMainMenu').onclick = function () {
    playSymmetricExit('back', 'return_main_menu');
  };
  $('btnVisibility').onclick = function () { sfx('modal'); openVisibilitySheet(); };
  $('btnNewPack').onclick = function () { sfx('modal'); openPackEditorSheet(null, true); };
  $('btnTools').onclick = function () { sfx('modal'); openToolsSheet('settings'); };
  $('btnTheme').onclick = function () { sfx('tap'); applyTheme(currentTheme === 'light' ? 'dark' : 'light'); schedulePrefSync(); };
  $('btnLang').onclick = function () {
    sfx('tap');
    currentLang = currentLang === 'zh' ? 'en' : 'zh';
    applyI18nStatic();
    schedulePrefSync();
    renderPackGallery();
    if (currentView === 'songs') renderSongsView();
    renderDetail(true);
  };
  $('btnNative').onclick = function () {
    playSymmetricExit('back', 'switch_to_native');
  };

  document.querySelectorAll('#mobileSubtabs .seg-tab').forEach(function (btn) {
    btn.onclick = function () { sfx('tap'); setSubtab(btn.getAttribute('data-subtab')); };
  });

  $('overlayBackdrop').onclick = function () { sfx('back'); closeSheet(); };
  $('sheetClose').onclick = function () { sfx('back'); closeSheet(); };

  function handleBackNavigation() {
    if (activePackPopover) { sfx('back'); closePackPopover(); return; }
    if (activeSheet) { sfx('back'); closeSheet(); return; }
    if (currentView === 'songs') {
      if (window.innerWidth <= 640 && currentSubtab === 'detail') { sfx('back'); setSubtab('songs'); return; }
      sfx('back');
      setView('packs', 'back');
      return;
    }
    playSymmetricExit('back', hostMode === 'main_menu_overlay' ? 'return_main_menu' : 'switch_to_native');
  }

  document.addEventListener('keydown', function (e) {
    if (e.key === 'Escape') handleBackNavigation();
  });

  applyTheme('light');
  applyI18nStatic();
  var booted = false;
  function boot() {
    if (booted || !window.arkWeb) return;
    booted = true;
    window.arkWeb.on('ark:revealed', function () {
      nativeRevealed = true;
      startEntryCurtainSweep();
    });
    window.arkWeb.on('ark:back', handleBackNavigation);
    window.arkWeb.on('ark:gameplay_enter', openCurtainIntoGame);
    window.arkWeb.on('studio:launch_aborted', function () {
      abortLaunchCurtain(currentLang === 'en' ? 'Game launch timed out' : '启动游玩超时，请重试');
    });
    window.arkWeb.on('studio:toast', function (p) { if (p && p.text) showToast(p.text); });
    window.arkWeb.on('studio:import_progress', function (p) {
      if (p) updateImportProgress(p.busy, p.progress, p.status);
    });
    window.arkWeb.on('studio:import_preview', function (preview) {
      if (preview) {
        sfx('modal');
        openImportPreviewSheet(preview);
      }
    });
    window.arkWeb.on('studio:refresh', function () {
      refreshFullSnapshot(true).then(function () {
        if (activeSheet === 'import') openImportSheet();
      });
    });
    window.arkWeb.on('studio:audio_tick', function (st) {
      if (!st) return;
      audioState = st;
      syncAudioUi();
    });
    if (window.arkWeb.initialData) {
      if (window.arkWeb.initialData._boot_theme) applyTheme(window.arkWeb.initialData._boot_theme);
      if (window.arkWeb.initialData._boot_lang === 'en' || window.arkWeb.initialData._boot_lang === 'zh') {
        currentLang = window.arkWeb.initialData._boot_lang;
        applyI18nStatic();
      }
    }
    window.arkWeb.ready();
    beginEntryCurtain();
    if (window.arkWeb.initialData && Array.isArray(window.arkWeb.initialData.packs)) {
      if (!introDone && !entryCoverDone) {
        pendingInitialSnap = window.arkWeb.initialData;
        playIntroCurtain();
      } else {
        applySnapshot(window.arkWeb.initialData, false);
      }
    } else {
      refreshFullSnapshot(false);
    }
  }
  if (window.arkWeb) boot();
  else window.addEventListener('arkWebReady', boot);
})();
