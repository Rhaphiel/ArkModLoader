import { defineConfig } from 'vitepress'

const rawBase = (process.env.VITEPRESS_BASE || '/').trim()
const base = rawBase === '/' ? '/' : `/${rawBase.replace(/^\/+|\/+$/g, '')}/`

export default defineConfig({
  base,
  lang: 'zh-CN',
  title: 'ArkModLoader Wiki',
  description: '面向 Arcaea（Cocos2d-x 3.12 + FMOD）的进程内 Mod 加载器与双端 SDK 文档（Beta 测试版）',
  lastUpdated: false,
  cleanUrls: true,

  head: [
    ['meta', { name: 'theme-color', content: '#7c5cff' }],
    ['meta', { name: 'og:type', content: 'website' }],
    ['meta', { name: 'og:title', content: 'ArkModLoader Wiki' }],
    ['meta', { name: 'og:description', content: 'Arcaea 进程内 Mod 加载器与 Lua / WebView / Wasm / C++20 双端 SDK 文档（3.2.0-beta 测试版）' }]
  ],

  markdown: {
    lineNumbers: true
  },

  themeConfig: {
    siteTitle: 'ArkModLoader Wiki',

    nav: [
      { text: '首页', link: '/' },
      { text: '指南与架构', link: '/guide/', activeMatch: '/guide/' },
      {
        text: 'API 文档',
        activeMatch: '/api/',
        items: [
          { text: '双端 SDK 总览', link: '/api/' },
          {
            text: 'Lua 5.4 SDK (49 命名空间 / 846 API)',
            items: [
              { text: '核心、事件与场景', link: '/api/lua-core-events' },
              { text: '玩法、时间轴与输入', link: '/api/lua-gameplay' },
              { text: '曲库、谱面与自定义音符', link: '/api/lua-charts-notes' },
              { text: 'UI、WebView、图形特效与立绘', link: '/api/lua-ui-graphics' },
              { text: '音频、VFS 与存储设置', link: '/api/lua-audio-storage' },
              { text: '剧情、世界、搭档、段位与回放', link: '/api/lua-extensions' },
              { text: '平台、网络、更新诊断、IPC 与管理器', link: '/api/lua-system-net' }
            ]
          },
          {
            text: '原生 C-ABI v2.2 & C++20 SDK',
            items: [
              { text: 'C-ABI v2.2 与 C++20 概览', link: '/api/c-abi-overview' },
              { text: '宿主内核接口表 (12 表)', link: '/api/c-abi-host' },
              { text: '运行时服务接口表 (12 表)', link: '/api/c-abi-runtime' },
              { text: '第一方扩展接口表 (7 表)', link: '/api/c-abi-extensions' },
              { text: '领域事件目录 (23 事件)', link: '/api/events-catalog' }
            ]
          }
        ]
      },
      { text: '示例 Mod', link: '/guide/examples' },
      {
        text: 'v3.2.0-beta',
        items: [
          { text: '版本：3.2.0-beta (Beta)', link: '/guide/' },
          { text: 'C-ABI：v2.2', link: '/api/c-abi-overview' },
          { text: 'Lua API：1.2.0', link: '/api/' }
        ]
      }
    ],

    sidebar: {
      '/guide/': [
        {
          text: '认识 ArkModLoader',
          collapsed: false,
          items: [
            { text: '免责声明与项目简介', link: '/guide/' },
            { text: '项目架构与实现说明', link: '/guide/architecture' },
            { text: '构建与验证指南', link: '/guide/quickstart' }
          ]
        },
        {
          text: 'Mod 开发与参考',
          collapsed: false,
          items: [
            { text: 'Mod 开发入门与清单规范', link: '/guide/mod-development' },
            { text: '离线 WebView UI 前端开发', link: '/guide/webview-ui' },
            { text: '沙箱隔离、权限与安全边界', link: '/guide/sandbox-security' },
            { text: '示例 Mod 说明', link: '/guide/examples' },
            { text: '.amod 签名打包与 VSCode 调试', link: '/guide/packaging-debug' }
          ]
        },
        {
          text: '版本维护与排错',
          collapsed: false,
          items: [
            { text: '网络扩展：社区更新与崩溃诊断（含服务器搭建）', link: '/guide/ops-extensions-and-server' },
            { text: 'Arcaea 版本升级流程', link: '/guide/version-upgrade' },
            { text: '常见问题 (FAQ)', link: '/guide/faq' }
          ]
        }
      ],

      '/api/': [
        {
          text: 'SDK 契约总览',
          collapsed: false,
          items: [
            { text: 'API 总览与约定', link: '/api/' },
            { text: '领域事件目录', link: '/api/events-catalog' }
          ]
        },
        {
          text: 'Lua 5.4 SDK 参考',
          collapsed: false,
          items: [
            { text: '核心、事件与场景', link: '/api/lua-core-events' },
            { text: '玩法、时间轴与输入', link: '/api/lua-gameplay' },
            { text: '曲库、谱面与自定义音符', link: '/api/lua-charts-notes' },
            { text: 'UI、WebView、图形特效与立绘', link: '/api/lua-ui-graphics' },
            { text: '音频、VFS 与存储设置', link: '/api/lua-audio-storage' },
            { text: '剧情、世界、搭档、段位与回放', link: '/api/lua-extensions' },
            { text: '平台、网络、更新诊断、IPC 与管理器', link: '/api/lua-system-net' }
          ]
        },
        {
          text: '原生 C-ABI v2.2 & C++20 SDK',
          collapsed: false,
          items: [
            { text: 'C-ABI v2.2 与 C++20 指南', link: '/api/c-abi-overview' },
            { text: '宿主内核接口表 (12 表)', link: '/api/c-abi-host' },
            { text: '运行时服务接口表 (12 表)', link: '/api/c-abi-runtime' },
            { text: '第一方扩展接口表 (7 表)', link: '/api/c-abi-extensions' }
          ]
        }
      ]
    },

    outline: {
      level: [2, 3],
      label: '本页目录'
    },

    search: {
      provider: 'local',
      options: {
        translations: {
          button: {
            buttonText: '搜索文档 / API',
            buttonAriaLabel: '搜索文档 / API'
          },
          modal: {
            noResultsText: '未找到相关文档或 API',
            resetButtonTitle: '清除查询条件',
            footer: {
              selectText: '选择',
              navigateText: '切换',
              closeText: '关闭'
            }
          }
        }
      }
    },

    docFooter: {
      prev: '上一页',
      next: '下一页'
    },

    returnToTopLabel: '回到顶部',
    sidebarMenuLabel: '目录',
    darkModeSwitchLabel: '主题切换',
    lightModeSwitchTitle: '切换浅色模式',
    darkModeSwitchTitle: '切换深色模式',

    socialLinks: [
      { icon: 'github', link: 'https://github.com/YueliForever/ArkModLoader' }
    ],

    footer: {
      message: 'ArkModLoader 3.2.0-beta · 仅供技术研究与离线/社区扩展实验，与 lowiro 无官方关联',
      copyright: 'ArkModLoader Documentation'
    }
  }
})
