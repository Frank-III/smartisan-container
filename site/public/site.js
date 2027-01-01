const $ = (selector) => document.querySelector(selector);
const all = (selector) => [...document.querySelectorAll(selector)];
function preference(key, value) {
  try {
    if (value) localStorage.setItem(key, value);
    return localStorage.getItem(key);
  } catch {
    return null;
  }
}
const languageParam = new URLSearchParams(location.search).get("lang");
let chinese = /^(zh|cn)(-|$)/i.test(
  languageParam || preference("lang") || navigator.language,
);
const t = (en, zh) => (chinese ? zh : en);
function setTheme(theme) {
  document.documentElement.dataset.theme = theme;
  $("#theme").setAttribute("aria-pressed", theme === "dark");
  $("#theme use").setAttribute("href", theme === "dark" ? "#sun" : "#moon");
}
setTheme(
  preference("theme") ||
    (matchMedia("(prefers-color-scheme: dark)").matches ? "dark" : "light"),
);
$("#theme").onclick = () => {
  const next =
    document.documentElement.dataset.theme === "dark" ? "light" : "dark";
  setTheme(next);
  preference("theme", next);
  if (tab < 0) openApp(current);
};

const features = [
  [
    "cube",
    "Native arm64",
    "原生 arm64",
    "Guest code runs directly on the phone’s CPU inside a regular app. Uninstall it to remove the container.",
    "容器内代码直接在手机 CPU 上运行。卸载应用即可移除容器。",
  ],
  [
    "mobile",
    "Adaptive display",
    "屏幕自适应",
    "The guest follows the screen’s proportions and density, including cutouts and foldable displays.",
    "根据屏幕比例和密度调整画面，适配挖孔屏与折叠屏内外屏。",
  ],
  [
    "layers",
    "Controls that tuck away",
    "可收起的控制栏",
    "Hide the navigation bar for a full screen. A foreground service keeps the guest running and lets you stop it from notifications.",
    "收起导航栏即可全屏显示。前台服务让容器在后台继续运行，点按通知即可停止。",
  ],
  [
    "book",
    "Streamed unpacking",
    "流式解包",
    "The app reads and verifies the rootfs sequentially without mapping the whole archive into memory.",
    "顺序读取并校验 rootfs，无需将整个压缩包映射到内存。",
  ],
  [
    "pulse",
    "Memory and process limits",
    "内存与进程守护",
    "A watchdog tracks physical memory usage (PSS) and caps the number of processes on Android 12 and later.",
    "守护程序监测实际内存占用（PSS），并针对 Android 12 及以上版本限制进程数。",
  ],
  [
    "terminal",
    "Staged diagnostics",
    "分阶段诊断",
    "Start one stage at a time and check last_trace.log to see how far the system got.",
    "逐步启动各阶段，通过 last_trace.log 确认系统启动进度。",
  ],
];
const layers = [
  [
    "mobile",
    "Host Android app",
    "宿主 Android 应用",
    "Displays frames, relays touch and key input, and manages the container lifecycle.",
    "显示画面，转发触控与按键事件，管理容器生命周期。",
    "SurfaceView · JNI",
  ],
  [
    "cube",
    "smtrt runtime",
    "smtrt 运行时",
    "Loads guest binaries, intercepts selected calls with Seccomp, and provides user-space Binder and a virtual file system.",
    "加载客户系统程序，通过 Seccomp 拦截指定调用，提供用户态 Binder 和虚拟文件系统。",
    "Seccomp · Binder · VFS",
  ],
  [
    "layers",
    "Virtual HALs + Android 17",
    "虚拟 HAL 与 Android 17",
    "Share display buffers with the host. SwiftShader renders Vulkan graphics in software.",
    "通过共享缓冲区向宿主传递画面。SwiftShader 以软件方式渲染 Vulkan 图形。",
    "Composer3 · SwiftShader",
  ],
];
function renderRows(items, mini = false) {
  return items
    .map(
      ([icon, en, zh, body, translation, short]) =>
        `<article class="${items === layers ? "card layer" : ""}"><svg viewBox="0 0 24 24"><use href="#${icon}"/></svg><div><h3>${t(en, zh)}</h3><p>${mini ? short : t(body, translation)}</p></div></article>`,
    )
    .join("");
}
let tab = -1;
const tabs = all(".tabs button");
function showTab(index) {
  tab = index;
  $("#container").hidden = index < 0;
  $("#art").hidden = index >= 0;
  const home = index < 0 && current === "home";
  $("#switcher span").textContent = home
    ? t("Container", "容器")
    : t("Home", "桌面");
  $("#switcher use").setAttribute("href", home ? "#cube" : "#house");
  tabs.forEach((button, i) => button.setAttribute("aria-pressed", i === index));
  all(".panel").forEach((panel, i) => (panel.hidden = i !== index));
  $(".title").textContent = [
    t("Container Control", "容器控制"),
    t("Architecture", "系统架构"),
    t("Devices", "机型兼容性"),
  ][index];
}
tabs.forEach((button, i) => (button.onclick = () => showTab(i)));
function check() {
  const n = all("#specs input:checked").length;
  $("#result").textContent =
    n === 4
      ? t(
          "Minimum met. Compatibility still varies.",
          "达到最低要求，实际兼容性仍需测试。",
        )
      : n + "/4 · " + t("Minimum requirements met", "项满足最低要求");
}
$("#specs").onchange = check;
let boot = 4,
  timer;
const historyPoints = [
  18, 19, 17, 23, 24, 21, 22, 27, 22, 28, 32, 44, 34, 31, 35, 27, 29, 28, 25,
  27, 31, 39, 36, 41, 39, 50, 41, 38, 36, 39, 33, 32, 30, 34, 32, 36, 38, 35,
  33, 36, 37,
];
function draw() {
  const d = historyPoints
    .map((v, i) => (i ? "L" : "M") + i * 6.5 + " " + (67 - v))
    .join(" ");
  $("#line").setAttribute("d", d);
  $("#area").setAttribute("d", d + "V68H0Z");
  const value = historyPoints.at(-1);
  $("#pss").textContent = boot === 4 ? 676 + 4 * value : boot * 180;
  $("#count").textContent = boot === 4 ? 16 + Math.floor(value / 15) : boot * 5;
}
function statusText() {
  $("#power").setAttribute("aria-checked", boot > 0);
  $("#led").style.background =
    boot === 4 ? "var(--call-green)" : boot ? "var(--warn)" : "var(--glyph)";
  $("#state").textContent =
    boot === 4
      ? t("Running", "运行中")
      : boot
        ? t("Starting", "启动中")
        : t("Stopped", "已停止");
  $("#stage").textContent = [
    "—",
    "smtrt",
    t("Core services", "核心服务"),
    "SurfaceFlinger",
    t("Full system", "完整系统"),
  ][boot];
  $("#restart").textContent = boot
    ? t("Restart container", "重新启动容器")
    : t("Start container", "启动容器");
  draw();
}
function changeBoot(step) {
  clearTimeout(timer);
  boot = step;
  if (step < 2) historyPoints.fill(0);
  if (step > 0 && step < 4) timer = setTimeout(() => changeBoot(step + 1), 850);
  statusText();
}
$("#restart").onclick = () => changeBoot(1);
$("#power").onclick = () => changeBoot(boot ? 0 : 1);
const guard = $("#guard");
guard.onclick = () =>
  guard.setAttribute(
    "aria-checked",
    guard.getAttribute("aria-checked") !== "true",
  );
setInterval(() => {
  if (
    !boot ||
    document.hidden ||
    matchMedia("(prefers-reduced-motion: reduce)").matches
  )
    return;
  const limit = guard.getAttribute("aria-checked") === "true" ? 47 : 61;
  const last = historyPoints.at(-1);
  historyPoints.shift();
  historyPoints.push(
    boot < 4
      ? boot * 8
      : Math.min(limit, Math.round(last * 0.7 + Math.random() * 19 + 1)),
  );
  draw();
}, 1100);
const translations = all("[data-zh]").map((el) => [el, el.textContent]);
let resetCopy;
function translate() {
  clearTimeout(resetCopy);
  document.documentElement.lang = t("en", "zh-CN");
  translations.forEach(([el, en]) => (el.textContent = t(en, el.dataset.zh)));
  $("#theme").setAttribute("aria-label", t("Dark mode", "深色模式"));
  $("#power").setAttribute("aria-label", t("Run container", "运行容器"));
  guard.setAttribute("aria-label", t("Memory guard", "内存守护"));
  $("#list").innerHTML = renderRows(features);
  $("#stack").innerHTML = renderRows(layers);
  $("#mini").innerHTML = renderRows(layers, true);
  $("#matrix").innerHTML = all("tbody tr")
    .slice(0, 2)
    .map(
      (row) =>
        `<div class="row">${row.cells[0].textContent}<small>${row.cells[2].textContent}</small></div>`,
    )
    .join("");

  showTab(tab);
  statusText();
  check();
}
$("#language").onclick = () => {
  chinese = !chinese;
  preference("lang", t("en", "zh"));
  const url = new URL(location.href);
  url.searchParams.set("lang", t("en", "zh-CN"));
  history.replaceState(null, "", url);
  translate();
};

$("#copy").onclick = async () => {
  clearTimeout(resetCopy);
  try {
    await navigator.clipboard.writeText($("pre code").textContent);
    $("#copy").textContent = t("Copied", "已复制");
  } catch {
    const range = document.createRange();
    range.selectNodeContents($("pre code"));
    getSelection().removeAllRanges();
    getSelection().addRange(range);
    $("#copy").textContent = t(
      "Selected · Copy manually",
      "已选中，请手动复制",
    );
  }
  resetCopy = setTimeout(
    () => ($("#copy").textContent = t("Copy commands", "复制命令")),
    2200,
  );
};

// iOS build commands copy + framed iPhone Duo video chapter seek controls
let resetCopyIos;
if ($("#copy-ios")) {
  $("#copy-ios").onclick = async () => {
    clearTimeout(resetCopyIos);
    try {
      await navigator.clipboard.writeText($("#ios-code").textContent);
      $("#copy-ios").textContent = t("Copied", "已复制");
    } catch {
      $("#copy-ios").textContent = t("Copy manually", "请手动复制");
    }
    resetCopyIos = setTimeout(
      () => ($("#copy-ios").textContent = t("Copy commands", "复制命令")),
      2200,
    );
  };
}
const duoVideo = $("#duo-video");
const chapterBtns = all(".chapter-btn");
if (duoVideo && chapterBtns.length) {
  chapterBtns.forEach((btn) => {
    btn.onclick = () => {
      const target = Number(btn.dataset.seek || 0);
      duoVideo.currentTime = target;
      duoVideo.play().catch(() => {});
      chapterBtns.forEach((b) =>
        b.setAttribute("aria-pressed", b === btn ? "true" : "false"),
      );
    };
  });
}

// iPhone Duo 8-shot gallery lightbox
const galleryShots = all("#duo-gallery .shot");
const lightbox = $("#duo-lightbox");
let lbIndex = 0;
function openLightbox(index) {
  if (!lightbox || !galleryShots.length) return;
  lbIndex = (index + galleryShots.length) % galleryShots.length;
  const card = galleryShots[lbIndex];
  const img = card.querySelector("img");
  $("#lb-img").src = img.src;
  $("#lb-img").alt = img.alt;
  $("#lb-title").textContent = card.querySelector("strong").textContent;
  $("#lb-sub").textContent = card.querySelector("small").textContent;
  $("#lb-count").textContent = `${lbIndex + 1} / ${galleryShots.length}`;
  if (!lightbox.open) lightbox.showModal();
}
if (lightbox && galleryShots.length) {
  galleryShots.forEach((card, i) => (card.onclick = () => openLightbox(i)));
  $("#lb-close").onclick = () => lightbox.close();
  $("#lb-prev").onclick = () => openLightbox(lbIndex - 1);
  $("#lb-next").onclick = () => openLightbox(lbIndex + 1);
  lightbox.onclick = (e) => {
    if (e.target === lightbox) lightbox.close();
  };
  document.addEventListener("keydown", (e) => {
    if (!lightbox.open) return;
    if (e.key === "ArrowLeft") openLightbox(lbIndex - 1);
    else if (e.key === "ArrowRight") openLightbox(lbIndex + 1);
  });
}

// Keep landing-page SVG and button rules out of the original artboards.
const shadow = $("#art").attachShadow({ mode: "open" });
shadow.innerHTML = `<link rel="stylesheet" href="artboard.css"><style>
[role=button],[role=switch]{cursor:pointer;touch-action:manipulation}
[role=button]:active{filter:brightness(.86)}
[role=button]:focus-visible,[role=switch]:focus-visible{outline:2px solid var(--blue);outline-offset:-2px}
.fi-red[aria-pressed=true]>div{border-radius:4px!important}
@keyframes spin{to{transform:rotate(360deg)}}
</style><div id="view"></div>`;
const view = shadow.querySelector("#view");
const find = (selector) => view.querySelector(selector);
const many = (selector) => [...view.querySelectorAll(selector)];
const cache = new Map();
let current = "home",
  revision = 0,
  ticker,
  retry;
new ResizeObserver(([entry]) => {
  $(".canvas").style.transform = "scale(" + entry.contentRect.width / 351 + ")";
}).observe($(".screen"));

$("#switcher").onclick = () => {
  if (retry) return openApp(retry);
  if (tab < 0 && current === "home") {
    revision++;
    showTab(0);
  } else openApp("home");
};
document.addEventListener("keydown", (event) => {
  if (event.key === "Escape") openApp("home");
});
async function openApp(name) {
  retry = null;
  const request = ++revision;
  const mode =
    document.documentElement.dataset.theme === "dark" ? "night" : "day";
  const url = `screens/${name}-${mode}.html`;
  try {
    if (!cache.has(url)) {
      const response = await fetch(url);
      if (!response.ok) throw Error(response.status);
      const html = await response.text();
      if (!html.includes('class="sy-screen"')) throw Error("Invalid screen");
      cache.set(url, html);
    }
  } catch {
    if (request === revision) {
      $("#switcher span").textContent = t("Retry", "重试");
      retry = name;
    }
    return;
  }
  if (request !== revision) return;
  clearInterval(ticker);
  current = name;
  view.innerHTML = cache.get(url);
  showTab(-1);
  wire(name);
}
function action(el, label, fn) {
  el.tabIndex = 0;
  el.setAttribute("role", "button");
  el.setAttribute("aria-label", label);
  el.onclick = fn;
  el.onkeydown = (e) => {
    if (e.key === "Enter" || e.key === " ") {
      e.preventDefault();
      el.click();
    }
  };
}
function link(el, name, label = name) {
  action(el, label, () => openApp(name));
}
const apps = {
  Camera: "camera",
  Gallery: "gallery",
  Notes: "notes",
  Calendar: "calendar",
  Clock: "world-clock",
  Music: "player",
  Settings: "set",
  Mail: "messages",
  "Idea Pills": "pill",
  "One Step": "sidebar",
  Write: "list",
  Browser: "search",
  Recorder: "recorder",
  "File Manager": "files",
  Compass: "compass",
  Weather: "weather",
  Contacts: "contacts",
  Calculator: "calculator",
  Radio: "player",
  Widgets: "left",
  Phone: "phone",
  Messages: "messages",
};
function wire(name) {
  if (name === "home") {
    for (const el of many(".sy-lch > div > div")) {
      const label = el.querySelector("span:last-child").textContent;
      link(el, apps[label], label);
    }
  } else if (name === "calculator") calculator();
  else if (name === "player") player();
  else if (name === "set") {
    const rows = many(".fc-item");
    link(rows[0], "network", "Network");
    const display = rows.find((row) => row.textContent === "Display");
    const dark = document.documentElement.dataset.theme === "dark";
    display.lastElementChild.outerHTML = `<span class="sw ${dark ? "on" : ""}"></span>`;
    action(display, "Dark mode", () => $("#theme").click());
    display.setAttribute("role", "switch");
    display.setAttribute("aria-checked", dark);
  } else if (name === "network") link(find(".cap-back"), "set", "Back");
  else if (name === "weather") {
    const [deny, agree] = many(".wth-answers span");
    link(deny, "home", "I Disagree");
    link(agree, "forecast", "I Agree");
  } else if (name === "notes" || name === "calendar") {
    const [deny, agree] = many(".fc-dialog b");
    link(deny, "home", deny.textContent);
    link(agree, name === "notes" ? "list" : "month", agree.textContent);
  } else if (name === "list")
    link(find(".sy-ns-list button"), "bang", "Big Bang");
  else if (name === "bang" || name === "chosen") {
    link(find(".tokens"), name === "bang" ? "chosen" : "bang", "Select words");
    link(find(".exit"), "list", "Close");
  } else if (name === "messages")
    link(
      many("div").find((el) => el.textContent === "Ada Lind"),
      "talk",
      "Ada Lind",
    );
  else if (name === "talk") link(find(".cap-back"), "messages", "Back");
  else if (name === "recorder") counter(name);
  else if (find(".fi-tab")) {
    many(".fi-tab").forEach((el, i) =>
      link(el, ["world-clock", "clk", "stopwatch", "timer"][i], el.textContent),
    );
    if (name === "world-clock") {
      const hands = many(".fi-housing path[transform]");
      function tick() {
        const now = new Date(),
          m = now.getMinutes(),
          s = now.getSeconds();
        [now.getHours() * 30 + m / 2, 6 * m + s / 10, 6 * s].forEach((a, i) =>
          hands[i].setAttribute("transform", `rotate(${a})`),
        );
      }
      tick();
      ticker = setInterval(tick, 1000);
    } else if (name !== "clk") counter(name);
  }
}

function calculator() {
  const digits = many('svg[viewBox="0 0 20 38"]');
  const display = digits[0].parentElement;
  display.setAttribute("role", "status");
  const masks = [63, 6, 91, 79, 102, 109, 125, 7, 127, 111];
  const operations = {
    "+": (a, b) => a + b,
    "−": (a, b) => a - b,
    "×": (a, b) => a * b,
    "÷": (a, b) => a / b,
  };
  let value = "0",
    left = 0,
    op = "",
    fresh = true,
    memory = 0;
  function drawDigits() {
    display.setAttribute("aria-label", value);
    const chars = value.replace(".", "").padStart(digits.length);
    digits.forEach((svg, i) => {
      const c = chars[i],
        mask = c === "-" ? 64 : c === "E" ? 121 : c === " " ? 0 : masks[c];
      [...svg.querySelectorAll("path")].forEach((path, j) =>
        path.setAttribute("opacity", mask & (1 << j) ? 1 : 0.035),
      );
      svg.querySelector("circle")?.remove();
      if (
        value.includes(".") &&
        i === digits.length - value.length + value.indexOf(".")
      ) {
        const point = document.createElementNS(svg.namespaceURI, "circle");
        point.setAttribute("cx", 24);
        point.setAttribute("cy", 36);
        point.setAttribute("r", 1.9);
        point.setAttribute("fill", svg.firstElementChild.getAttribute("fill"));
        svg.append(point);
      }
    });
  }
  function format(n) {
    if (!Number.isFinite(n) || Math.abs(n) >= 1e9) return "E";
    const places = 9 - String(Math.trunc(n)).length - (n < 0 && n > -1 ? 1 : 0);
    if (places < 0) return "E";
    const result = String(+n.toFixed(places));
    return result.includes("e") || result.replace(".", "").length > 9
      ? "E"
      : result;
  }
  function press(key) {
    const n = Number(value);
    if (key === "AC") {
      value = "0";
      op = "";
      fresh = true;
    } else if (key === "mc") memory = 0;
    else if (key === "mr") {
      value = format(memory);
      fresh = true;
    } else if (/^[0-9.]$/.test(key)) {
      let next = fresh || value === "E" ? "0" : value;
      if (key === ".") {
        if (!next.includes(".")) next += ".";
      } else next = next === "0" ? key : next + key;
      if (next.replace(".", "").length <= digits.length) value = next;
      fresh = false;
    } else if (value === "E") return;
    else if (key === "m+" || key === "m−") {
      memory += key === "m+" ? n : -n;
      fresh = true;
    } else if (key === "±") {
      value = format(-n);
    } else {
      if (op && !fresh) value = format(operations[op](left, n));
      left = Number(value);
      op = key === "=" || value === "E" ? "" : key;
      fresh = true;
    }
    drawDigits();
  }
  many(".sy-key").forEach(
    (btn) => (btn.onclick = () => press(btn.textContent)),
  );
  drawDigits();
}

function player() {
  const vinyl = find('svg[width="126"]').parentElement.parentElement;
  const arm = find('svg[width="304"]');
  const icon = find('svg[width="28"] path');
  const control = icon.closest("div");
  const pause = icon.getAttribute("d");
  let playing = true;
  if (!matchMedia("(prefers-reduced-motion: reduce)").matches) {
    vinyl.style.animation = "spin 3s linear infinite";
    arm.style.transition = "transform .55s ease-in-out";
  }
  action(control, "Pause", () => {
    playing = !playing;
    vinyl.style.animationPlayState = playing ? "running" : "paused";
    arm.style.transform = playing ? "rotate(0deg)" : "rotate(-19deg)";
    icon.setAttribute("d", playing ? pause : "M6 3v18l15-9Z");
    control.setAttribute("aria-label", playing ? "Pause" : "Play");
  });
}

// Change only the numerals, retaining the SVG strokes, spacing and punctuation.
const numerals = [
  "M9 1Q1 1 1 14T9 27T17 14T9 1Z",
  "M4 6L10 1V27",
  "M1 8Q2 1 9 1T17 8Q17 12 1 27H17",
  "M1 5Q6 -1 13 2T9 14Q17 14 17 21T1 24",
  "M14 27V1L1 19H17",
  "M17 1H3L2 13Q16 8 17 19T1 24",
  "M15 2Q1 -3 1 18Q1 27 9 27T17 19T1 16",
  "M1 1H17L5 27",
  "M9 14C-1 14 -1 1 9 1S19 14 9 14C-2 14 -2 27 9 27S20 14 9 14",
  "M2 26Q17 31 17 9Q17 1 9 1T1 9T17 12",
];
function counter(name) {
  const rec = name === "recorder",
    down = name === "timer";
  const lcd = find('svg[viewBox$=" 28"]');
  const paths = [...lcd.querySelectorAll("path")].filter((_, i) => i % 3 !== 2);
  const button = find(rec ? ".fi-red" : down ? 'svg[width="18"]' : ".fi-start");
  const control = down ? button.parentElement : button;
  const reset = rec
    ? control.nextElementSibling
    : down
      ? find('svg[width="17"]').parentElement
      : find(".fi-housing");
  const hand = find('path[d="M0 15V-79"],path[d="M0 0V-58"]');
  let elapsed = 0,
    started = null,
    duration = 0;
  function render() {
    const time = elapsed + (started === null ? 0 : performance.now() - started);
    const ms = down ? Math.max(0, duration - time) : time;
    if (down && ms === 0 && started !== null) stop();
    const pad = (n) => String(Math.floor(n) % 100).padStart(2, "0");
    const text =
      pad(ms / 60000) + pad((ms / 1000) % 60) + (down ? "" : pad(ms / 10));
    paths.forEach((path, i) => path.setAttribute("d", numerals[text[i]]));
    lcd.setAttribute("aria-label", text.match(/../g).join(":"));
    hand?.setAttribute("transform", `rotate(${ms * 0.006})`);
  }
  function stop() {
    clearInterval(ticker);
    if (started !== null) elapsed += performance.now() - started;
    started = null;
    control.setAttribute("aria-pressed", false);
    if (!rec) control.querySelector("path").setAttribute("d", "M6 3v18l15-9Z");
  }
  action(control, rec ? "Record" : "Start or pause", () => {
    if (started !== null) {
      stop();
      return;
    }
    if (down) {
      if (!duration) duration = 60000;
      if (elapsed >= duration) elapsed = 0;
    }
    started = performance.now();
    control.setAttribute("aria-pressed", true);
    if (!rec)
      control
        .querySelector("path")
        .setAttribute("d", "M6 5h4v14H6zm8 0h4v14h-4z");
    ticker = setInterval(render, down ? 100 : 40);
  });
  action(reset, "Reset", () => {
    stop();
    elapsed = duration = 0;
    render();
  });
  if (down) {
    const ruler = find(".fi-ruler");
    function adjust(delta) {
      if (started !== null) return;
      elapsed = 0;
      duration = (duration + delta + 600000) % 600000;
      render();
    }
    action(ruler, "Add one minute", () => adjust(60000));
    ruler.onwheel = (e) => {
      e.preventDefault();
      adjust(e.deltaY > 0 ? 60000 : -60000);
    };
  }
}
function updateClock() {
  $("#time").textContent = new Date()
    .toLocaleTimeString("en-US", { hour: "numeric", minute: "2-digit" })
    .split(" ")[0];
}
updateClock();
setInterval(updateClock, 1000);
translate();
openApp("home");
