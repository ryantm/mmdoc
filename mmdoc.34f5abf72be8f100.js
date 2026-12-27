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

//// Collapsible nested sidebar entries
const SIDEBAR_AUTO_COLLAPSE_DESCENDANTS = 6
const SIDEBAR_AUTO_COLLAPSE_TOTAL = 24
const SIDEBAR_AUTO_COLLAPSE_LARGE_BRANCH = 3

function getSidebarCollapseStorageKey() {
  const baseEl = document.querySelector('base[href]')
  let scope
  if (baseEl !== null) {
    try {
      scope = new URL('.', document.baseURI).pathname
    } catch (error) {
      scope = normalizedPagePath(window.location.pathname)
    }
  } else {
    scope = normalizedPagePath(window.location.pathname)
  }
  return `mmdoc-sidebar-collapsed:${scope}`
}

function loadSidebarCollapseState(storageKey) {
  try {
    const raw = localStorage.getItem(storageKey)
    if (!raw)
      return {}
    const parsed = JSON.parse(raw)
    if (parsed !== null && typeof parsed === 'object' && !Array.isArray(parsed))
      return parsed
  } catch (error) {}
  return {}
}

function saveSidebarCollapseState(storageKey, state) {
  try {
    localStorage.setItem(storageKey, JSON.stringify(state))
  } catch (error) {}
}

function setSidebarBranchCollapsed(branch, collapsed) {
  const expanded = !collapsed
  branch.dataset.collapsed = String(collapsed)
  const toggle = branch.querySelector(':scope > .sidebar-branch-row > .sidebar-branch-toggle')
  const label = branch.dataset.branchLabel || 'section'
  if (toggle !== null) {
    toggle.setAttribute('aria-expanded', String(expanded))
    const actionLabel = expanded ? `Collapse ${label}` : `Expand ${label}`
    toggle.setAttribute('aria-label', actionLabel)
    toggle.setAttribute('title', actionLabel)
  }
  for (let i = 0; i < branch.children.length; i++) {
    const child = branch.children[i]
    if (child.tagName === 'UL' || child.tagName === 'OL')
      child.hidden = collapsed
  }
}

function setupCollapsibleSidebar() {
  const sidebar = document.querySelector('nav.sidebar')
  if (sidebar === null)
    return

  const allItems = sidebar.querySelectorAll('li')
  const totalItems = allItems.length
  const storageKey = getSidebarCollapseStorageKey()
  const savedState = loadSidebarCollapseState(storageKey)
  const seenIds = new Map()
  let sublistCounter = 0

  for (let i = 0; i < allItems.length; i++) {
    const li = allItems[i]
    const sublists = []
    for (let j = 0; j < li.children.length; j++) {
      const child = li.children[j]
      if (child.tagName === 'UL' || child.tagName === 'OL')
        sublists.push(child)
    }
    if (sublists.length === 0)
      continue

    /* Compute nesting depth (1 = top-level li with nested list) */
    let depth = 0
    let cur = li.parentElement
    while (cur !== null && cur !== sidebar) {
      if (cur.tagName === 'UL' || cur.tagName === 'OL')
        depth++
      cur = cur.parentElement
    }

    let descendantCount = 0
    for (let j = 0; j < sublists.length; j++)
      descendantCount += sublists[j].querySelectorAll('li').length

    /* Collect header nodes (everything before the first nested list) */
    const headerNodes = []
    for (let node = li.firstChild; node !== null; node = node.nextSibling) {
      if (node.nodeType === 1 && (node.tagName === 'UL' || node.tagName === 'OL'))
        break
      headerNodes.push(node)
    }

    let directLink = null
    for (let j = 0; j < headerNodes.length; j++) {
      const node = headerNodes[j]
      if (node.nodeType === 1 && node.tagName === 'A') {
        directLink = node
        break
      }
      if (node.nodeType === 1) {
        const innerLink = node.querySelector('a')
        if (innerLink !== null) {
          directLink = innerLink
          break
        }
      }
    }

    let labelText = ''
    if (directLink !== null) {
      labelText = (directLink.textContent || '').trim()
    } else {
      for (let j = 0; j < headerNodes.length; j++)
        labelText += headerNodes[j].textContent || ''
      labelText = labelText.trim()
    }

    let baseId = ''
    if (directLink !== null && directLink.getAttribute('href')) {
      baseId = `href:${directLink.getAttribute('href')}`
    } else {
      baseId = `text:${depth}:${labelText}`
    }
    const occ = (seenIds.get(baseId) || 0) + 1
    seenIds.set(baseId, occ)
    const entryId = occ === 1 ? baseId : `${baseId}#${occ}`

    li.classList.add('sidebar-branch')
    li.dataset.tocId = entryId
    li.dataset.branchLabel = labelText || 'section'

    /* Assign deterministic IDs to nested lists for aria-controls */
    const controlledIds = []
    for (let j = 0; j < sublists.length; j++) {
      if (!sublists[j].id)
        sublists[j].id = `sidebar-sublist-${++sublistCounter}`
      controlledIds.push(sublists[j].id)
    }

    const row = document.createElement('div')
    row.className = 'sidebar-branch-row'

    if (directLink !== null && headerNodes.every(n => n === directLink ||
        (n.nodeType === 3 && n.textContent.trim() === ''))) {
      for (let j = 0; j < headerNodes.length; j++) {
        if (headerNodes[j] !== directLink)
          headerNodes[j].remove()
      }
      row.appendChild(directLink)
    } else {
      const labelEl = document.createElement('div')
      labelEl.className = 'sidebar-branch-label'
      for (let j = 0; j < headerNodes.length; j++)
        labelEl.appendChild(headerNodes[j])
      if (directLink === null) {
        labelEl.addEventListener('click', () => {
          const next = li.dataset.collapsed !== 'true'
          li.dataset.userState = 'true'
          setSidebarBranchCollapsed(li, next)
          savedState[entryId] = next
          saveSidebarCollapseState(storageKey, savedState)
        })
      }
      row.appendChild(labelEl)
    }

    const toggle = document.createElement('button')
    toggle.type = 'button'
    toggle.className = 'sidebar-branch-toggle'
    toggle.setAttribute('aria-controls', controlledIds.join(' '))
    toggle.addEventListener('click', () => {
      const next = li.dataset.collapsed !== 'true'
      li.dataset.userState = 'true'
      setSidebarBranchCollapsed(li, next)
      savedState[entryId] = next
      saveSidebarCollapseState(storageKey, savedState)
    })
    row.appendChild(toggle)
    li.insertBefore(row, sublists[0])

    const shouldAutoCollapse =
      descendantCount >= SIDEBAR_AUTO_COLLAPSE_DESCENDANTS ||
      (totalItems >= SIDEBAR_AUTO_COLLAPSE_TOTAL &&
        (descendantCount >= SIDEBAR_AUTO_COLLAPSE_LARGE_BRANCH || depth >= 2))

    const hasSaved = Object.prototype.hasOwnProperty.call(savedState, entryId)
    let collapsed
    if (hasSaved) {
      li.dataset.userState = 'true'
      collapsed = Boolean(savedState[entryId])
    } else {
      collapsed = shouldAutoCollapse
    }
    setSidebarBranchCollapsed(li, collapsed)
  }
}

setupCollapsibleSidebar()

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

  /* Auto-expand strict ancestor branches enclosing the active page unless the
   * user explicitly collapsed them and saved that preference in localStorage. */
  const ownLi = currentPageLink.closest('li')
  let branch = ownLi && ownLi.parentElement
    ? ownLi.parentElement.closest('li.sidebar-branch')
    : null
  while (branch !== null) {
    if (branch.dataset.collapsed === 'true' && branch.dataset.userState !== 'true')
      setSidebarBranchCollapsed(branch, false)
    branch = branch.parentElement ? branch.parentElement.closest('li.sidebar-branch') : null
  }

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
          el.tagName === 'TABLE'
            ? 'Scrollable table'
            : el.classList.contains('mmdoc-math-display')
              ? 'Scrollable equation'
              : 'Scrollable code block')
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

  const elems = Array.from(document.querySelectorAll('main pre code, main table, main .mmdoc-math-display'))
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
  const elems = document.querySelectorAll('main pre code, main table, main .mmdoc-math-display')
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
