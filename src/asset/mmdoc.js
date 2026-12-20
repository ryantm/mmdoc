//// Viewport
function syncVisualViewport() {
  const vv = window.visualViewport
  if (!vv)
    return

  const root = document.documentElement.style
  if (vv.scale > 1.01 ||
      (Math.abs(vv.height - window.innerHeight) <= 1 && vv.offsetTop <= 0)) {
    if (root.getPropertyValue('--viewport-height'))
      root.removeProperty('--viewport-height')
    if (root.getPropertyValue('--viewport-top'))
      root.removeProperty('--viewport-top')
    return
  }

  root.setProperty('--viewport-height', `${vv.height}px`)
  root.setProperty('--viewport-top', `${Math.max(0, vv.offsetTop)}px`)
}

if (window.visualViewport) {
  syncVisualViewport()
  window.visualViewport.addEventListener('resize', syncVisualViewport)
  window.visualViewport.addEventListener('scroll', syncVisualViewport)
  window.addEventListener('orientationchange', syncVisualViewport)
}

//// Sidebar
const sidebarMedia = window.matchMedia('(max-width: 700px)')

function getSidebarClosed() {
  let closed = null
  try { closed = localStorage.getItem('sidebar-closed') } catch (error) {}
  return (closed ?? 'false') === 'true'
}

function isSidebarVisible() {
  const checked = document.getElementById('sidebar-checkbox').checked
  return sidebarMedia.matches ? checked : !checked
}

function updateSidebarToggle(visible) {
  const label = visible ? 'Hide table of contents' : 'Show table of contents'
  const expanded = String(visible)
  document.querySelectorAll('.sidebar-toggle').forEach(button => {
    if (button.getAttribute('aria-expanded') !== expanded)
      button.setAttribute('aria-expanded', expanded)
    if (button.getAttribute('aria-label') !== label) {
      button.setAttribute('aria-label', label)
      button.setAttribute('title', label)
    }
  })
  const mainSection = document.getElementById('main')
  if (mainSection !== null) {
    const nextInert = sidebarMedia.matches && visible
    if (mainSection.inert !== nextInert)
      mainSection.inert = nextInert
  }
}

function setSidebarVisible(visible) {
  const cb = document.getElementById('sidebar-checkbox')
  const nextChecked = sidebarMedia.matches ? visible : !visible
  if (cb.checked !== nextChecked)
    cb.checked = nextChecked
  updateSidebarToggle(visible)
}

function toggleSidebar() {
  setSidebarVisible(!isSidebarVisible())
  if (!sidebarMedia.matches) {
    try { localStorage.setItem('sidebar-closed', String(!isSidebarVisible())) } catch (error) {}
  }
  showCurrentPageInSidebar()
}

function closeSidebarOnMobileNavigation() {
  if (!sidebarMedia.matches)
    return

  setSidebarVisible(false)
}

function setupSidebar() {
  document.querySelectorAll('.sidebar-toggle').forEach(button => {
    button.addEventListener('click', toggleSidebar)
  })
  const sidebar = document.querySelector('nav.sidebar')
  if (sidebar !== null) {
    sidebar.addEventListener('click', event => {
      if (event.target.closest('a[href]') !== null)
        closeSidebarOnMobileNavigation()
    })
  }
  sidebarMedia.addEventListener('change', event => {
    setSidebarVisible(event.matches ? false : !getSidebarClosed())
  })
  window.addEventListener('keydown', event => {
    if (event.key !== 'Escape' || !sidebarMedia.matches || !isSidebarVisible())
      return
    event.preventDefault()
    setSidebarVisible(false)
    const toggle = document.querySelector('.sidebar-toggle')
    if (toggle !== null)
      toggle.focus()
  })
  setSidebarVisible(sidebarMedia.matches ? false : !getSidebarClosed())
}

setupSidebar()

function normalizedPagePath(pathname) {
  const withoutIndex = pathname.replace(/\/index\.html?$/i, '')
  return withoutIndex.replace(/\/$/, '') || '/'
}

function scrollSidebarToLink(sidebar, link) {
  if (!isSidebarVisible())
    return
  window.requestAnimationFrame(() => {
    const sidebarRect = sidebar.getBoundingClientRect()
    if (sidebarRect.height === 0)
      return

    const linkRect = link.getBoundingClientRect()
    const offset = linkRect.top + linkRect.height / 2 -
      (sidebarRect.top + sidebarRect.height / 2)

    sidebar.scrollTop += offset
  })
}

function showCurrentPageInSidebar() {
  const sidebar = document.querySelector('nav.sidebar')
  if (sidebar === null)
    return

  const currentOrigin = window.location.origin
  const currentPath = normalizedPagePath(window.location.pathname)
  const currentHash = window.location.hash
  let firstMatch = null
  let hashMatch = null
  const links = sidebar.getElementsByTagName('a')
  for (let i = 0; i < links.length; i++) {
    const link = links[i]
    if (!link.hasAttribute('href') || link.origin !== currentOrigin)
      continue
    if (normalizedPagePath(link.pathname) !== currentPath)
      continue
    if (firstMatch === null)
      firstMatch = link
    if (currentHash !== '' && link.hash === currentHash) {
      hashMatch = link
      break
    }
  }

  const currentPageLink = hashMatch ?? firstMatch
  if (currentPageLink === null)
    return

  const prevCurrent = sidebar.querySelector('a[aria-current="page"]')
  if (prevCurrent !== null && prevCurrent !== currentPageLink)
    prevCurrent.removeAttribute('aria-current')
  if (prevCurrent !== currentPageLink)
    currentPageLink.setAttribute('aria-current', 'page')
  scrollSidebarToLink(sidebar, currentPageLink)
}

showCurrentPageInSidebar()
window.addEventListener('hashchange', showCurrentPageInSidebar)

//// Theme

function getDefaultTheme() {
  return window.matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light'
}

function getSelectedTheme() {
  let theme = null
  try { theme = localStorage.getItem('theme') } catch (error) {}
  return theme === 'light' || theme === 'dark' ? theme : getDefaultTheme()
}

function saveSelectedTheme(theme) {
  try { localStorage.setItem('theme', theme) } catch (error) {}
}

function updateThemeToggle(theme) {
  const dark = theme === 'dark'
  const pressed = String(dark)
  const label = dark ? 'Switch to light theme' : 'Switch to dark theme'
  document.querySelectorAll('.theme-toggle').forEach(button => {
    if (button.getAttribute('aria-pressed') !== pressed)
      button.setAttribute('aria-pressed', pressed)
    if (button.getAttribute('aria-label') !== label) {
      button.setAttribute('aria-label', label)
      button.setAttribute('title', label)
    }
  })
}

function applyTheme(theme) {
  const root = document.documentElement
  const addClass = theme === 'dark' ? 'dark-theme' : 'light-theme'
  const removeClass = theme === 'dark' ? 'light-theme' : 'dark-theme'
  if (root.classList.contains(removeClass))
    root.classList.remove(removeClass)
  if (!root.classList.contains(addClass))
    root.classList.add(addClass)
  updateThemeToggle(theme)
}

function toggleTheme() {
  const next = getSelectedTheme() === 'dark' ? 'light' : 'dark'
  saveSelectedTheme(next)
  applyTheme(next)
}

document.querySelectorAll('.theme-toggle').forEach(el => {
  el.addEventListener('click', toggleTheme)
})
applyTheme(getSelectedTheme())

//// Keyboard-scrollable regions (zero initial TBT: check only visible elements
//// on first paint, and observe the rest lazily on first scroll or Tab key)
function updateScrollableBatch(elems) {
  if (elems.length === 0)
    return
  const states = elems.map(el => el.scrollWidth > el.clientWidth + 1)
  for (let i = 0; i < elems.length; i++) {
    const el = elems[i]
    if (states[i]) {
      if (el.getAttribute('role') !== 'region') {
        el.setAttribute('tabindex', '0')
        el.setAttribute('role', 'region')
        el.setAttribute(
          'aria-label',
          el.tagName === 'TABLE' ? 'Scrollable table' : 'Scrollable code block')
      }
    } else if (el.getAttribute('role') === 'region') {
      el.removeAttribute('tabindex')
      el.removeAttribute('role')
      el.removeAttribute('aria-label')
    }
  }
}

let scrollableObserverStarted = false

function startScrollableObserver() {
  if (scrollableObserverStarted || typeof IntersectionObserver !== 'function')
    return
  scrollableObserverStarted = true
  const visible = new Set()
  const observer = new IntersectionObserver(entries => {
    const toCheck = []
    for (let i = 0; i < entries.length; i++) {
      const entry = entries[i]
      if (entry.isIntersecting) {
        visible.add(entry.target)
        toCheck.push(entry.target)
      } else {
        visible.delete(entry.target)
      }
    }
    updateScrollableBatch(toCheck)
  }, { rootMargin: '200px 0px' })

  const elems = Array.from(document.querySelectorAll('main pre code, main table'))
  let idx = 0
  function observeChunk() {
    const end = Math.min(idx + 50, elems.length)
    for (; idx < end; idx++)
      observer.observe(elems[idx])
    if (idx < elems.length)
      setTimeout(observeChunk, 0)
  }
  observeChunk()

  let resizeTimer = null
  window.addEventListener('resize', () => {
    clearTimeout(resizeTimer)
    resizeTimer = setTimeout(() => {
      updateScrollableBatch(Array.from(visible))
    }, 150)
  })
}

window.addEventListener('load', () => {
  const initial = []
  const elems = document.querySelectorAll('main pre code, main table')
  const limit = Math.min(elems.length, 6)
  for (let i = 0; i < limit; i++)
    initial.push(elems[i])
  updateScrollableBatch(initial)
  const scroller = document.querySelector('.main-scroll')
  if (scroller !== null)
    scroller.addEventListener('scroll', startScrollableObserver, { once: true, passive: true })
  window.addEventListener('keydown', event => {
    if (event.key === 'Tab')
      startScrollableObserver()
  }, { once: true })
})

function isInteractiveTarget(target) {
  return target.closest(
    'a, button, input, select, textarea, [contenteditable="true"]') !== null
}

window.addEventListener('keydown', (event) => {
  if (event.defaultPrevented || event.altKey || event.ctrlKey || event.metaKey ||
      event.shiftKey || isInteractiveTarget(event.target))
    return

  let button = null
  if (event.key === 'ArrowLeft') {
    button = document.getElementById('chapter-previous-button')
  }
  else if (event.key === 'ArrowRight') {
    button = document.getElementById('chapter-next-button')
  }
  if (button !== null) {
    event.preventDefault()
    button.click()
  }
})
