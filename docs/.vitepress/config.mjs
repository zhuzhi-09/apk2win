import { defineConfig } from 'vitepress'

const repo = 'https://github.com/zhuzhi-09/apk2win'

export default defineConfig({
  lang: 'zh-CN',
  title: 'apk2win',
  description: '在 Windows 上直接运行 Android 应用，不用虚拟机。使用手册。',
  base: '/apk2win/',
  lastUpdated: true,
  cleanUrls: true,
  // Notes for developers and the table of contents for readers on GitHub.
  srcExclude: ['manual.md', 'robolectric.md', 'x86dbt-process-model.md'],
  head: [['link', { rel: 'icon', type: 'image/svg+xml', href: '/apk2win/logo.svg' }]],
  markdown: {
    container: { tipLabel: '提示', warningLabel: '注意', dangerLabel: '危险', infoLabel: '说明', detailsLabel: '详细' },
    config(md) {
      // Parts of README.md are included; its links are to files of the repository.
      md.core.ruler.push('repository-links', (state) => {
        // The notices that GitHub knows, too; VitePress has no setting for their titles.
        const titles = { note: '说明', tip: '提示', important: '重要', warning: '注意', caution: '小心' }
        for (const t of state.tokens) if (t.type === 'github_alert_open') t.meta.title = titles[t.meta.type] ?? t.meta.title
        for (const block of state.tokens) for (const t of block.children ?? []) {
          const href = t.type === 'link_open' ? t.attrGet('href') : null
          if (href && /^(tools|experiments|native|src)\/|^(HANDOFF|NOTICE|LICENSE)/.test(href)) t.attrSet('href', `${repo}/blob/main/${href}`)
        }
      })
    },
  },
  themeConfig: {
    logo: '/logo.svg',
    nav: [
      { text: '快速上手', link: '/guide/start' },
      { text: '出了问题', link: '/help/troubleshooting' },
      { text: '能用哪些应用', link: '/help/apps' },
    ],
    sidebar: [
      {
        text: '开始',
        items: [
          { text: '下载和编译', link: '/guide/install' },
          { text: '快速上手', link: '/guide/start' },
        ],
      },
      {
        text: '日常使用',
        items: [
          { text: '启动和关机', link: '/guide/power' },
          { text: '窗口和标签页', link: '/guide/windows' },
          { text: '鼠标、键盘和输入法', link: '/guide/input' },
          { text: '安装和卸载应用', link: '/guide/apk' },
          { text: '和 Windows 交换东西', link: '/guide/files' },
          { text: '网络', link: '/guide/network' },
          { text: '内存和速度', link: '/guide/performance' },
        ],
      },
      {
        text: '帮助',
        items: [
          { text: '出了问题', link: '/help/troubleshooting' },
          { text: '能用哪些应用', link: '/help/apps' },
          { text: '隐私和安全', link: '/help/security' },
          { text: '更新和卸载', link: '/help/update' },
        ],
      },
      {
        text: '更多',
        items: [
          { text: 'adb', link: '/more/adb' },
          { text: 'Ubuntu', link: '/more/ubuntu' },
        ],
      },
    ],
    socialLinks: [{ icon: 'github', link: repo }],
    editLink: { pattern: `${repo}/edit/main/docs/:path`, text: '在 GitHub 上修改这一页' },
    footer: {
      message: '以 Apache-2.0 许可证发布。Android 是 Google LLC 的商标，Windows 是微软集团的商标，本项目和它们都没有关系。<br>图标里的安卓机器人基于 Google 创作并分享的作品修改，按 <a href="https://creativecommons.org/licenses/by/3.0/">CC BY 3.0</a> 许可使用。',
      copyright: '实验项目，不是成品',
    },
    search: {
      provider: 'local',
      options: {
        miniSearch: {
          options: {
            // Chinese has no spaces between words: every character, and every two next to each other, are a word.
            tokenize(text) {
              const words = []
              for (const [w] of text.toLowerCase().matchAll(/[a-z0-9_.-]+|[\u3400-\u9fff]+/g)) {
                if (w.charCodeAt(0) < 0x3400) { words.push(w); continue }
                if (w.length === 1) words.push(w)
                for (let i = 0; i + 1 < w.length; i++) words.push(w.slice(i, i + 2))
              }
              return words
            },
          },
          searchOptions: { combineWith: 'AND', prefix: true, fuzzy: false, boost: { title: 4, text: 2, titles: 1 } },
        },
        translations: {
          button: { buttonText: '搜索', buttonAriaLabel: '搜索' },
          modal: {
            displayDetails: '显示详细内容',
            resetButtonTitle: '清除',
            backButtonTitle: '关闭',
            noResultsText: '没有找到',
            footer: { selectText: '打开', navigateText: '切换', closeText: '关闭' },
          },
        },
      },
    },
    outline: { label: '本页内容', level: [2, 3] },
    docFooter: { prev: '上一页', next: '下一页' },
    lastUpdated: { text: '最后更新', formatOptions: { dateStyle: 'long' } },
    darkModeSwitchLabel: '外观',
    lightModeSwitchTitle: '换成浅色',
    darkModeSwitchTitle: '换成深色',
    sidebarMenuLabel: '目录',
    returnToTopLabel: '回到顶部',
    skipToContentLabel: '跳到正文',
    externalLinkIcon: true,
    notFound: { title: '没有这一页', quote: '网址可能变了，从首页或搜索里找找看。', linkText: '回到首页', linkLabel: '回到首页' },
  },
})
