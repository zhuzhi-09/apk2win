<script setup>
// The menu under the title: the three projects. The same file is in the repositories of all three.
// The title stays a link to the home page: without JavaScript, and with Ctrl or the middle button.
import { nextTick, onBeforeUnmount, onMounted, ref } from 'vue'
import { useData } from 'vitepress'

const { site } = useData()
const host = 'https://zhuzhi-09.github.io'
const projects = [
  { name: 'apk2win', what: '在 Windows 上运行安卓应用' },
  { name: 'wKernel64', what: '在 Windows 上运行 x86_64 Linux' },
  { name: 'wKernel-AArch64', what: '在 Windows 上运行 arm64 Linux' },
]

const mark = ref(), menu = ref(), open = ref(false), place = ref({})
let title

const links = () => [...(menu.value?.querySelectorAll('a') ?? [])]
function show(focus) {
  const r = title.getBoundingClientRect()
  place.value = { top: `${r.bottom - 6}px`, left: `${Math.max(8, r.left - 8)}px` }
  open.value = true
  title.setAttribute('aria-expanded', 'true')
  if (focus) nextTick(() => links()[0]?.focus())
}
function hide(back) {
  if (!open.value) return
  open.value = false
  title.setAttribute('aria-expanded', 'false')
  if (back) title.focus()
}
function click(e) {
  if (e.button || e.ctrlKey || e.shiftKey || e.altKey || e.metaKey) return
  e.preventDefault()
  open.value ? hide() : show(e.detail === 0) // 0: by the keyboard
}
function key(e) {
  if (e.key === ' ' || e.key === 'ArrowDown') { e.preventDefault(); show(true) } else if (e.key === 'Escape') hide(true)
}
function move(e) {
  const l = links(), i = l.indexOf(document.activeElement)
  const to = { ArrowDown: (i + 1) % l.length, ArrowUp: (i + l.length - 1) % l.length, Home: 0, End: l.length - 1 }[e.key]
  if (to !== undefined) { e.preventDefault(); l[to].focus() } else if (e.key === 'Escape') hide(true)
}
const outside = (e) => { if (!title.contains(e.target) && !menu.value?.contains(e.target)) hide() }
const away = () => hide()

onMounted(() => {
  title = mark.value.closest('a')
  title.classList.add('vp-raw') // VitePress would go home before we hear of the click
  title.setAttribute('role', 'button')
  title.setAttribute('aria-haspopup', 'menu')
  title.setAttribute('aria-expanded', 'false')
  title.addEventListener('click', click)
  title.addEventListener('keydown', key)
  document.addEventListener('pointerdown', outside)
  document.addEventListener('focusin', outside)
  window.addEventListener('resize', away)
  window.addEventListener('scroll', away, { passive: true }) // on a phone the title goes with the page
})
onBeforeUnmount(() => {
  title.removeEventListener('click', click)
  title.removeEventListener('keydown', key)
  document.removeEventListener('pointerdown', outside)
  document.removeEventListener('focusin', outside)
  window.removeEventListener('resize', away)
  window.removeEventListener('scroll', away)
})
</script>

<template>
  <svg ref="mark" class="projects-mark" :class="{ open }" viewBox="0 0 24 24" width="20" height="20" aria-hidden="true"><path d="M7 10l5 5 5-5z" fill="currentColor" /></svg>
  <Teleport v-if="open" to="body">
    <nav ref="menu" class="projects" role="menu" aria-label="三个项目" :style="place" @keydown="move">
      <!-- target: they are on the same host, and VitePress would look for them in this site. -->
      <a v-for="p in projects" :key="p.name" role="menuitem" target="_self" :href="`${host}/${p.name}/`" :aria-current="site.title === p.name ? 'true' : undefined">
        <img :src="`${host}/${p.name}/logo.svg`" width="32" height="32" alt="" />
        <span><b>{{ p.name }}</b><small>{{ p.what }}</small></span>
        <svg v-if="site.title === p.name" viewBox="0 0 24 24" width="20" height="20" aria-hidden="true"><path d="M9 16.200l-3.500-3.500-1.400 1.400L9 19 20 8l-1.400-1.400z" fill="currentColor" /></svg>
      </a>
    </nav>
  </Teleport>
</template>

<style>
.projects-mark { flex: none; margin-left: 2px; color: var(--md-on-surface-variant); transition: transform 0.2s; }
.projects-mark.open { transform: rotate(180deg); }
.projects {
  position: fixed;
  z-index: 100;
  width: min(320px, calc(100vw - 16px));
  padding: 8px;
  border-radius: 20px;
  background-color: var(--md-surface-container-high);
  box-shadow: 0 1px 2px rgb(0 0 0 / 0.3), 0 2px 6px 2px rgb(0 0 0 / 0.15);
}
.projects a { display: flex; align-items: center; gap: 12px; min-height: 56px; padding: 8px 12px; border-radius: 12px; color: var(--md-on-surface); }
.projects a:hover, .projects a:focus-visible { background-color: var(--md-hover); }
.projects a[aria-current] { background-color: var(--md-secondary-container); color: var(--md-on-secondary-container); }
.projects a > span { flex: 1; min-width: 0; }
.projects b { display: block; font-size: 15px; font-weight: 500; line-height: 22px; }
.projects small { display: block; font-size: 12.5px; line-height: 18px; color: var(--md-on-surface-variant); }
.projects a > svg { flex: none; }
@media (prefers-reduced-motion: reduce) { .projects-mark { transition: none; } }
</style>
