// Without the fonts of the default theme: Chinese comes from the system anyway, and there is less to load.
import { h } from 'vue'
import DefaultTheme from 'vitepress/theme-without-fonts'
import Projects from './Projects.vue'
import './style.css'

export default {
  extends: DefaultTheme,
  Layout: () => h(DefaultTheme.Layout, null, { 'nav-bar-title-after': () => h(Projects) }),
}
