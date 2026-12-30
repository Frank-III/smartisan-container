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
let chinese = (preference("lang") || navigator.language.split("-")[0]) === "zh";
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
let tab = 0;
const tabs = all(".tabs button");
function showTab(index) {
  tab = index;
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
  const n = all("input:checked").length;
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
  translate();
};
translate();
$("#copy").onclick = async () => {
  clearTimeout(resetCopy);
  try {
    await navigator.clipboard.writeText($("code").textContent);
    $("#copy").textContent = t("Copied", "已复制");
  } catch {
    const range = document.createRange();
    range.selectNodeContents($("code"));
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
