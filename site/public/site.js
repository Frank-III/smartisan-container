// Smartisan OS on iPhone Duo. Plain script, no build step, no dependencies.
const $ = (selector, root = document) => root.querySelector(selector);
const all = (selector, root = document) => [...root.querySelectorAll(selector)];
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
const still = matchMedia("(prefers-reduced-motion: reduce)");
const clamp = (n, low, high) => Math.min(high, Math.max(low, n));
const rad = (degrees) => (degrees * Math.PI) / 180;
const onTranslate = [];

function watch(el, fn, threshold = 0) {
  new IntersectionObserver((entries) => fn(entries.at(-1).isIntersecting), {
    threshold,
  }).observe(el);
}
// Hind has no tabular figures, so moving numbers sit in fixed cells.
function digits(el, text) {
  if (el.dataset.v === text) return;
  el.dataset.v = text;
  while (el.childNodes.length > text.length) el.lastChild.remove();
  while (el.childNodes.length < text.length)
    el.append(document.createElement("span"));
  [...text].forEach((c, i) => {
    const cell = el.childNodes[i];
    if (cell.textContent !== c) cell.textContent = c;
    cell.className = /[.:]/.test(c) ? "n p" : "n";
  });
}

// A short mechanical click: keys, tiles and the hinge's detents all use it.
let audioCtx;
function playClick(freq = 640, dur = 0.018, gainVal = 0.055) {
  try {
    const Ctx = window.AudioContext || window.webkitAudioContext;
    if (!Ctx || navigator.userActivation?.hasBeenActive === false) return;
    if (!audioCtx) audioCtx = new Ctx();
    if (audioCtx.state === "suspended") audioCtx.resume();
    const osc = audioCtx.createOscillator();
    const gain = audioCtx.createGain();
    osc.type = "triangle";
    osc.frequency.setValueAtTime(freq, audioCtx.currentTime);
    osc.frequency.exponentialRampToValueAtTime(
      Math.min(140, freq * 0.6),
      audioCtx.currentTime + dur,
    );
    gain.gain.setValueAtTime(gainVal, audioCtx.currentTime);
    gain.gain.exponentialRampToValueAtTime(0.001, audioCtx.currentTime + dur);
    osc.connect(gain);
    gain.connect(audioCtx.destination);
    osc.start();
    osc.stop(audioCtx.currentTime + dur);
  } catch {}
}

/* ---- Line breaks ---------------------------------------------------- */
// Names and measures stay in one piece. Chinese, which browsers will break
// between any two characters, breaks between phrases instead.
const names =
  /iPhone (?:18 Pro Max|Duo)|Smartisan OS(?: 8\.5(?:\.2)?)?|(?:Android|iOS|Xcode) [\d.]+|iOS 应用|ART \.odex|Boot Image|system_server JARs?|[\d.]+ (?:\p{Script=Han}|(?:s|ms|GB|MB|MiB|Hz|kHz|px)\b)|Pro Max/gu;
const whole = /(《[^》]+》|文件系统|麦克风|代码页|生命周期|上一版)/;
const splitter =
  window.Intl?.Segmenter && new Intl.Segmenter("zh", { granularity: "word" });
const breaks = {
  han: /\p{Script=Han}/u,
  // Close the phrase they follow: particles, then the tails of longer nouns.
  close:
    /^([的了着过地得个里上下中内外前后时们]|起来|之前|之内|[吗呢吧器者性化屏号机栏度量率式型版类包表件品档区端层键片头板库码盒态面格色词项条张次枚人台声页风])$/,
  // Open the phrase they lead.
  open: /^([在把从用由给让被和与或不也就都只很再没一这那每各第以为是有跟按将向对免先后还才最更又并所其请冷热多要比到进于]|以及|还有)$/,
};
function phrases(text) {
  const words = text
      .split(whole)
      .flatMap((part) =>
        whole.test(part)
          ? [part]
          : [...splitter.segment(part)].map(({ segment }) => segment),
      ),
    out = [""];
  words.forEach((word, i) => {
    const before = words[i - 1] ?? "",
      after = words[i + 1] ?? "";
    if (
      breaks.han.test(word[0]) &&
      breaks.han.test(before.at(-1) ?? "") &&
      !breaks.close.test(word) &&
      !breaks.open.test(before) &&
      (before.length > 1 || breaks.close.test(before)) &&
      // A lone character starts a phrase only if its other half follows.
      (word.length > 1 ||
        breaks.open.test(word) ||
        (after.length === 1 && breaks.han.test(after) && !breaks.close.test(after)))
    )
      out.push("");
    out[out.length - 1] += word;
  });
  return out;
}
function typeset(root) {
  const walker = document.createTreeWalker(root, NodeFilter.SHOW_TEXT),
    nodes = [];
  while (walker.nextNode()) nodes.push(walker.currentNode);
  for (const node of nodes) {
    const parent = node.parentElement;
    if (parent.closest("#art, #container, .tile, pre, code, svg")) continue;
    const text = node.data.replace(names, (name) => name.replace(/ /g, "\u00a0"));
    if (text !== node.data) node.data = text;
    if (!splitter || !/\p{Script=Han}{2}/u.test(text)) continue;
    parent.classList.add("phrased");
    node.replaceWith(
      ...phrases(text).flatMap((part, i) =>
        i ? [document.createElement("wbr"), part] : [part],
      ),
    );
  }
}
// For copy that changes while the page is open.
function put(el, text) {
  if (el.copy === text) return;
  el.copy = text;
  el.textContent = text;
  typeset(el);
}

/* ---- Video helpers ------------------------------------------------- */
// Some static hosts ignore Range requests, which leaves a video unable to
// seek, or unable to play at all in Safari. Fetch those whole instead.
function dependable(video) {
  async function whole() {
    const src = video.getAttribute("src");
    if (!src || src.startsWith("blob:") || video.dataset.whole === src) return;
    video.dataset.whole = src;
    try {
      const blob = await (await fetch(src)).blob();
      if (video.getAttribute("src") !== src) return;
      const { currentTime, paused } = video;
      video.src = URL.createObjectURL(blob);
      video.currentTime = currentTime;
      if (!paused) video.play().catch(() => {});
    } catch {}
  }
  video.addEventListener("error", whole);
  video.addEventListener("loadedmetadata", () => {
    const { seekable } = video;
    if (!seekable.length || seekable.end(seekable.length - 1) < 0.5) whole();
  });
}
// The record turns once every 1.8 s, so two turns make a clean loop. The clip
// itself runs on into One Step, so two copies hand over to each other at 3.6 s.
function spin(first) {
  const second = first.cloneNode();
  second.removeAttribute("id");
  second.removeAttribute("poster");
  second.removeAttribute("aria-label");
  delete second.dataset.label;
  second.autoplay = false;
  second.style.opacity = 0;
  let live = first,
    spare = second,
    wanted = false,
    swapping = false,
    lead = 0.05;
  for (const video of [first, second]) {
    video.muted = true;
    dependable(video);
  }
  function step() {
    if (!wanted) return;
    requestAnimationFrame(step);
    if (swapping || live.currentTime < 3.6 - lead) return;
    swapping = true;
    const old = live,
      next = spare;
    next.play().then(
      () => {
        // Start the next copy as early as it was late this time.
        lead = clamp(lead + old.currentTime - 3.6 - next.currentTime, 0, 0.3);
        next.style.opacity = 1;
        live = next;
        spare = old;
        setTimeout(() => (old.style.opacity = 0), 140);
        setTimeout(() => {
          old.pause();
          old.currentTime = 0;
          swapping = false;
        }, 320);
      },
      () => {
        old.currentTime = 0;
        swapping = false;
      },
    );
  }
  return {
    second,
    get frame() {
      return live;
    },
    run(on) {
      if (on === wanted) return;
      wanted = on;
      if (!on) return [first, second].forEach((video) => video.pause());
      live.play().catch(() => {});
      step();
    },
  };
}

/* ---- 1. Hero -------------------------------------------------------- */
{
  const hero = $(".hero"),
    first = $("#loop-a");
  if (still.matches) {
    first.autoplay = false;
    first.load();
  } else {
    const loop = spin(first);
    first.after(loop.second);
    watch($("#hero-duo"), loop.run, 0.05);
    hero.addEventListener("pointermove", (e) => {
      if (e.pointerType === "mouse")
        hero.style.setProperty(
          "--sheen",
          212 + (e.clientX / innerWidth - 0.5) * 130 + "deg",
        );
    });
  }
}

/* ---- 2. Fold -------------------------------------------------------- */
// Two leaves and a barrel in CSS 3D. Lengths are in u, 1/1372 of the unfolded
// width. The left leaf carries the cover display on its back.
{
  const stage = $("#fold-stage"),
    fit = $(".fold-fit"),
    cam = $(".fold-cam"),
    rig = $("#rig"),
    slider = $("#hinge-slider"),
    fader = $("#fader");
  const LEAF = 686,
    HEIGHT = 980,
    RADIUS = 96,
    LENS = 3200, // camera distance, as in .fold-cam
    ROOM = 1050, // tallest the phone may appear
    STEPS = 12,
    half = Math.PI / 4 / STEPS;

  const strip = (x, y, w, a, more = "", cls = "") =>
    `<i class="edge ${cls}" data-a="${a}" style="--x:${x.toFixed(2)};--y:${y.toFixed(2)};--w:${w.toFixed(2)};--a:${a}deg;${more}"></i>`;
  const corner = (cx, cy, from) =>
    Array.from({ length: STEPS }, (_, i) => {
      const a = from + ((i + 0.5) * 90) / STEPS,
        r = RADIUS * Math.cos(half);
      return strip(
        cx + r * Math.sin(rad(a)),
        cy - r * Math.cos(rad(a)),
        2 * RADIUS * Math.sin(half) + 1.4,
        a,
      );
    }).join("");
  const inner =
    '<div class="face"><div class="duo-body"><div class="duo-screen"></div><i class="rim"></i><i class="notch"></i><i class="notch low"></i></div><i class="dim"></i><i class="shade"></i><i class="glare"></i><i class="seam"></i></div>';
  const nub = (x, y, w, h, cls = "") =>
    `<i class="nub ${cls}" style="left:calc(${x}*var(--u));top:calc(${y}*var(--u));width:calc(${w}*var(--u));height:calc(${h}*var(--u))"></i>`;
  const near = LEAF - RADIUS,
    low = HEIGHT - RADIUS;
  // Order matters. Browsers sort 3D layers by cutting them along each other's
  // planes in document order. With both faces first, nothing ever cuts a face.
  rig.innerHTML = `
    <div class="leaf r">${inner}</div>
    <div class="leaf l">
      ${inner}
      <div class="face cover"><div class="glass"><img src="media/raw/cover.webp" alt="" width="900" height="1309"></div><i class="eye"></i></div>
    </div>
    <div class="leaf r">
      ${strip(near / 2, 0, near + 1, 0) + corner(near, RADIUS, 0) + strip(LEAF, HEIGHT / 2, low - RADIUS + 1, 90) + corner(near, low, 90) + strip(near / 2, HEIGHT, near + 1, 180) + strip(0, HEIGHT / 2, HEIGHT, 270, "", "gasket")}
      ${nub(324, -7, 81, 14) + nub(434, -7, 81, 14) + nub(679, 282, 14, 121, "tall")}
      ${strip(364.5, -7, 81, 0, "--h:14;--z:-18") + strip(474.5, -7, 81, 0, "--h:14;--z:-18") + strip(693, 342.5, 121, 90, "--h:14;--z:-18")}
    </div>
    <div class="leaf l">
      ${strip(RADIUS + near / 2, 0, near + 1, 0) + corner(RADIUS, RADIUS, 270) + strip(0, HEIGHT / 2, low - RADIUS + 1, 270) + corner(RADIUS, low, 180) + strip(RADIUS + near / 2, HEIGHT, near + 1, 180) + strip(LEAF, HEIGHT / 2, HEIGHT, 90, "", "gasket")}
    </div>
    <div class="barrel">${Array.from({ length: 7 }, (_, i) => `<i class="stave" data-a="${(i - 3) * 27}" style="--a:${(i - 3) * 27}deg"></i>`).join("")}</div>`;
  const [right, left, rightEdges, leftEdges, barrel] = rig.children;
  const edges = [rightEdges, leftEdges].map((leaf) =>
    all(".edge:not(.gasket)", leaf).map((el) => [el, rad(+el.dataset.a)]),
  );
  const staves = all(".stave", barrel).map((el) => [el, rad(+el.dataset.a)]);

  // Key light above the left shoulder, plus a tight highlight towards the eye.
  const unit = (v) => v.map((n) => n / Math.hypot(...v));
  const light = unit([-0.42, -0.62, 0.66]),
    gloss = unit([light[0], light[1], light[2] + 1]);
  function lit(x, y, z, pitch) {
    const c = Math.cos(pitch),
      s = Math.sin(pitch),
      n = [x, y * c - z * s, y * s + z * c];
    const dot = (v) => n[0] * v[0] + n[1] * v[1] + n[2] * v[2];
    const glow = (dot(light) * 0.5 + 0.5) ** 1.7,
      spark = Math.max(0, dot(gloss)) ** 22;
    return (100 * Math.min(1, glow * 0.82 + spark * 0.5)).toFixed(1) + "%";
  }

  let angle = 180,
    last = 180,
    tween = null,
    drag = null,
    raf = 0,
    seen = false,
    touched = false,
    shift = 0,
    rise = 0,
    back = 0,
    lean = 0,
    leanTo = 0,
    pitch = 0,
    pitchTo = 0;

  function pose() {
    const F = 180 - angle,
      open = Math.sin(rad(F)),
      pr = -32.5 * Math.sin(Math.PI * (F / 180) ** 0.68) + lean,
      pl = F + pr,
      tilt = -12 * open + pitch;

    // Frame it like a photographer: project the corners, centre what they
    // span, and step back when a leaf swinging at the lens would not fit.
    const s = Math.sin(rad(tilt)),
      c = Math.cos(rad(tilt)),
      ends = [
        [LEAF * Math.cos(rad(pr)), -LEAF * Math.sin(rad(pr))],
        [-LEAF * Math.cos(rad(pl)), LEAF * Math.sin(rad(pl))],
        [-19 * Math.sin(rad(F / 2)), 0],
      ];
    for (let i = 0; i < 4; i++) {
      const xs = [],
        ys = [];
      for (const [x, z] of ends)
        for (const y of [-HEIGHT / 2, HEIGHT / 2]) {
          const k = LENS / (LENS + back - y * s - z * c);
          xs.push((x + shift) * k);
          ys.push((y * c - z * s + rise) * k);
        }
      const top = Math.min(...ys),
        low = Math.max(...ys);
      shift -= (Math.min(...xs) + Math.max(...xs)) / 2;
      rise -= (top + low) / 2;
      back = Math.max(0, ((LENS + back) * (low - top)) / ROOM - LENS);
    }

    const set = (el, name, value) => el.style.setProperty(name, value);
    set(rig, "--shift", shift.toFixed(2));
    set(rig, "--rise", rise.toFixed(2));
    set(rig, "--back", (-back).toFixed(2));
    set(rig, "--tilt", tilt.toFixed(3) + "deg");
    set(rig, "--pr", pr.toFixed(3) + "deg");
    set(rig, "--pl", pl.toFixed(3) + "deg");
    set(barrel, "--pb", ((pr + pl) / 2 + 180).toFixed(3) + "deg");
    set(rig, "--crease", (0.1 + 0.9 * open ** 0.8).toFixed(3));
    const facing = (a) => Math.sin(rad(a)) * light[0] + Math.cos(rad(a)) * light[2];
    set(right, "--dim", clamp(0.16 * (0.66 - facing(pr)) + 0.8 * ((F - 92) / 88), 0, 0.85).toFixed(3));
    set(left, "--dim", clamp(0.5 * (0.66 - facing(pl)), 0, 0.5).toFixed(3));
    set(right, "--glare", (40 + lean * 9 - F * 1.15).toFixed(1) + "%");
    set(left, "--glare", (-74 + lean * 9 + F * 1.15).toFixed(1) + "%");

    const p = rad(tilt);
    edges.forEach((strips, i) => {
      const a = rad(i ? pl : pr);
      for (const [el, e] of strips)
        set(el, "--lit", lit(Math.sin(e) * Math.cos(a), -Math.cos(e), -Math.sin(e) * Math.sin(a), p));
    });
    for (const [el, e] of staves) {
      const a = rad((pr + pl) / 2 + 180) + e;
      set(el, "--lit", lit(Math.sin(a), 0, Math.cos(a), p));
    }
    read();
  }

  const angleText = $("#angle"),
    facts = $("#posture-res");
  angleText.innerHTML = "<span></span><sup>°</sup>";
  function read() {
    const n = Math.round(angle);
    angleText.firstChild.textContent = n;
    if (document.activeElement !== slider || tween || drag) slider.value = n;
    set180(fader, angle / 180);
    const posture =
      n >= 165
        ? t("Unfolded", "展开")
        : n <= 15
          ? t("Cover display", "外屏")
          : t("Half open", "半开");
    // Past 66° the cover has turned away and the inner screens face you.
    const copy =
      n > 66
        ? t("2854 × 1774 px<br>Home grid 6 × 5", "2854 × 1774 像素<br>桌面 6 × 5")
        : t("1774 × 2580 px<br>Home grid 6 × 6", "1774 × 2580 像素<br>桌面 6 × 6");
    if (facts.copy !== copy) facts.innerHTML = facts.copy = copy;
    $("#posture").textContent = posture;
    slider.setAttribute("aria-valuetext", `${n}°, ${posture}`);
    for (const button of presets)
      button.setAttribute(
        "aria-pressed",
        Math.abs(angle - button.dataset.angle) < 1.5,
      );
    if (touched && Math.floor(last / 15) !== Math.floor(angle / 15))
      playClick(260 + angle, 0.012, 0.035);
    last = angle;
  }
  const set180 = (el, at) => el.style.setProperty("--at", at.toFixed(4));
  const presets = all(".presets button", stage);

  const ease = (p) => (p < 0.5 ? 4 * p ** 3 : 1 - (-2 * p + 2) ** 3 / 2);
  function frame(now) {
    raf = 0;
    let busy = false;
    if (tween) {
      tween.start ??= now;
      const p = Math.min(1, (now - tween.start) / tween.ms);
      angle = tween.from + (tween.to - tween.from) * ease(p);
      if (p < 1) busy = true;
      else {
        // The hinge has magnets at both ends.
        if (touched && tween.to % 180 === 0) playClick(150, 0.055, 0.12);
        tween = null;
      }
    }
    lean += (leanTo - lean) * 0.11;
    pitch += (pitchTo - pitch) * 0.11;
    if (Math.abs(leanTo - lean) + Math.abs(pitchTo - pitch) > 0.02) busy = true;
    pose();
    if (record && seen) {
      paintRecord();
      busy = true;
    }
    if (busy) wake();
  }
  function wake() {
    raf ||= requestAnimationFrame(frame);
  }
  function turn(to, ms) {
    if (still.matches) angle = to;
    else tween = { from: angle, to, ms: ms ?? 420 + Math.abs(to - angle) * 4.6 };
    wake();
  }

  slider.addEventListener("input", () => {
    touched = true;
    tween = null;
    angle = +slider.value;
    wake();
  });
  for (const button of presets)
    button.onclick = () => {
      touched = true;
      turn(+button.dataset.angle);
    };
  fit.addEventListener("pointerdown", (e) => {
    if (e.button) return;
    const box = cam.getBoundingClientRect(),
      hinge = box.left + box.width * (0.5 + shift / 1372);
    touched = true;
    tween = null;
    drag = {
      x: e.clientX,
      from: angle,
      side: angle < 66 || e.clientX < hinge ? -1 : 1,
      k: 180 / (box.width * 0.62),
    };
    fit.setPointerCapture(e.pointerId);
    stage.classList.add("held");
    leanTo = pitchTo = 0;
  });
  fit.addEventListener("pointermove", (e) => {
    if (drag) {
      const d = (e.clientX - drag.x) * drag.k;
      angle = clamp(
        drag.from < 4 ? Math.abs(d) : drag.from + d * drag.side,
        0,
        180,
      );
      wake();
    } else if (e.pointerType === "mouse" && !still.matches) {
      const box = stage.getBoundingClientRect();
      leanTo = ((e.clientX - box.left) / box.width - 0.5) * 9;
      pitchTo = (0.5 - (e.clientY - box.top) / box.height) * 7;
      wake();
    }
  });
  const drop = () => {
    if (!drag) return;
    drag = null;
    stage.classList.remove("held");
    if (angle > 0 && angle < 24) turn(0, 260);
    else if (angle < 180 && angle > 158) turn(180, 260);
  };
  fit.addEventListener("pointerup", drop);
  fit.addEventListener("pointercancel", drop);
  fit.addEventListener("pointerleave", () => {
    leanTo = pitchTo = 0;
    wake();
  });
  fit.addEventListener("dragstart", (e) => e.preventDefault());

  // The engraved scale: one tick per degree.
  const marks = [];
  for (let d = 0; d <= 180; d++) {
    const kind = d % 15 ? (d % 5 ? "t" : "t t5") : "t t15";
    marks.push(
      `<line class="${kind}" x1="${(d / 1.8).toFixed(3)}%" x2="${(d / 1.8).toFixed(3)}%" y1="30" y2="${d % 15 ? (d % 5 ? 41 : 48) : 58}"/>`,
    );
    if (d % 30 === 0)
      marks.push(`<text x="${d / 1.8}%" y="14">${d}</text>`);
  }
  $("#scale").innerHTML = `<svg>${marks.join("")}</svg>`;

  // Screens. The vinyl one plays live on both leaves at once.
  const scenes = [
    ["vinyl", "Vinyl", "黑胶"],
    ["ios-multitask", "iOS × Smartisan", "iOS × Smartisan"],
    ["home", "Home", "桌面"],
    ["recents", "Recents", "多任务"],
    ["notes", "Notes", "便签"],
    ["onestep-vinyl", "One Step", "一步"],
    ["bigbang", "Big Bang", "大爆炸"],
    ["calc", "Calculator", "计算器"],
    ["recorder", "Recorder", "录音机"],
    ["springboard", "iOS icon", "iOS 图标"],
  ];
  const screens = [$(".duo-screen", right), $(".duo-screen", left)];
  const list = $("#filmstrip");
  list.innerHTML = scenes
    .map(
      ([file]) =>
        `<button type="button" data-scene="${file}"><img src="media/raw/${file}.webp" width="1600" height="1126" alt="" loading="lazy" decoding="async"><span></span></button>`,
    )
    .join("");
  let scene, record;
  function paintRecord() {
    const video = record.loop.frame;
    if (video.readyState < 2) return;
    record.canvases.forEach((canvas, i) => {
      const x = i ? 0 : 661;
      canvas.getContext("2d").drawImage(video, x, 0, 661, 930, x, 0, 661, 930);
      canvas.classList.add("on");
    });
  }
  let turntable;
  async function choose(name, user) {
    scene = name;
    for (const button of all("button", list)) {
      const on = button.dataset.scene === name;
      button.setAttribute("aria-pressed", on);
      if (on)
        list.scrollTo({
          left: button.offsetLeft - (list.clientWidth - button.offsetWidth) / 2,
          behavior: user && !still.matches ? "smooth" : "auto",
        });
    }
    const pair = screens.map((screen) => {
      let img = $(`[data-scene="${name}"]`, screen);
      if (!img) {
        img = new Image();
        img.dataset.scene = name;
        img.alt = "";
        img.src = `media/raw/${name}.webp`;
        screen.append(img);
      }
      return img;
    });
    await Promise.all(pair.map((img) => img.decode().catch(() => {})));
    if (scene !== name) return;
    screens.forEach((screen, i) => {
      for (const el of screen.children) el.classList.toggle("on", el === pair[i]);
    });
    record?.loop.run(false);
    record = null;
    if (name === "vinyl" && !still.matches) {
      if (!turntable) {
        const source = document.createElement("video");
        source.src = "media/raw/v12-vinyl-loop.mp4";
        source.playsInline = true;
        source.setAttribute("playsinline", "");
        source.setAttribute("muted", "");
        source.preload = "auto";
        turntable = {
          loop: spin(source),
          canvases: screens.map((screen) => {
            const canvas = document.createElement("canvas");
            canvas.width = 1322;
            canvas.height = 930;
            screen.append(canvas);
            return canvas;
          }),
        };
      }
      record = turntable;
      record.loop.run(seen);
      wake();
    }
    if (user && angle < 90) turn(180);
  }
  list.onclick = (e) => {
    const button = e.target.closest("button");
    if (!button) return;
    touched = true;
    playClick(700, 0.014, 0.04);
    choose(button.dataset.scene, true);
  };
  watch(
    stage,
    (now) => {
      seen = now;
      record?.loop.run(now);
      if (now) wake();
    },
    0.02,
  );
  watch(
    stage,
    (now) => {
      if (now && !touched && angle === 180 && !tween) turn(115, 1700);
    },
    0.5,
  );
  onTranslate.push(() => {
    all("button", list).forEach((button, i) => {
      $("span", button).textContent = t(scenes[i][1], scenes[i][2]);
    });
    read();
  });
  choose("notes");
  pose();
}

/* ---- 3. Film -------------------------------------------------------- */
const film = (() => {
  // [segment start, where the scene has settled, name]
  const reels = {
    v12: {
      src: "media/raw/v12-vinyl-screen.mp4",
      secs: 21.13,
      sound: true,
      marks: [
        [0, 0, "Home", "桌面"],
        [1.8, 2, "Vinyl", "黑胶"],
        [7.3, 7.65, "One Step", "一步"],
        [9.95, 10.3, "Notes", "便签"],
        [12.05, 12.35, "Big Bang", "大爆炸"],
        [16, 16.35, "Recents", "多任务"],
        [18.5, 18.8, "About", "关于手机"],
      ],
      note: [
        "Recorded on the iPhone Duo Simulator in Xcode 27.3. The music is The Parent Company Symphony, synthesized for this project.",
        "录制于 Xcode 27.3 的 iPhone Duo 模拟器。配乐《母公司交响曲》为本项目合成。",
      ],
    },
    v11: {
      src: "media/smartisan-iphone-duo-v11-framed.mp4",
      secs: 32.9,
      sound: false,
      marks: [
        [0, 0, "Cover", "外屏"],
        [5.73, 6.05, "Home", "桌面"],
        [7.7, 7.95, "One Step", "一步"],
        [11.5, 11.75, "Notes", "便签"],
        [14, 14.25, "Big Bang", "大爆炸"],
        [19.5, 19.75, "Recents", "多任务"],
        [21.7, 21.95, "Calculator", "计算器"],
        [27, 27.25, "About", "关于手机"],
      ],
      note: [
        "Two recordings from the iPhone Duo Simulator joined by a cut, first the cover display and then the inner one. Silent.",
        "iPhone Duo 模拟器上的两段录屏剪接而成，先外屏，后内屏。无声。",
      ],
    },
  };
  const video = $("#film-video"),
    duo = $("#film-duo"),
    box = $(".reel", duo),
    panel = $(".console"),
    chapters = $(".chapters"),
    list = $("#chapters"),
    seek = $("#film-seek"),
    sound = $("#film-sound"),
    glow = $("#glow").getContext("2d");
  let reel = "v12",
    visible = false,
    hold = still.matches, // the viewer pressed pause
    scrubbing = false,
    shown = 0, // time of the frame on screen, which lags the clock in a seek
    lit = 0;
  const CUT = 5.735; // v11: cover display before, inner display after
  dependable(video);
  function present(time) {
    shown = time;
    box.classList.toggle("closed", reel === "v11" && time < CUT);
  }
  video.requestVideoFrameCallback?.(function next(_, { mediaTime }) {
    present(mediaTime);
    follow();
    video.requestVideoFrameCallback(next);
  });

  function follow() {
    const { marks, secs } = reels[reel];
    const now = video.currentTime;
    digits($("#film-clock"), `${Math.floor(now / 60)}:${(now % 60).toFixed(1).padStart(4, "0")}`);
    if (!scrubbing) seek.value = now;
    chapters.style.setProperty("--p", clamp((now / secs) * 100, 0, 100) + "%");
    const at = marks.findLastIndex(([start]) => now >= start - 0.01);
    [...list.children].forEach((li, i) => li.classList.toggle("on", i === at));
    seek.setAttribute("aria-valuetext", `${now.toFixed(1)} s, ${t(marks[at][2], marks[at][3])}`);
    if (!video.requestVideoFrameCallback && !video.seeking) present(now);
    box.classList.toggle(
      "dip",
      reel === "v11" && ((now > 5.4 && now < 6) || now < CUT !== shown < CUT),
    );
    if (performance.now() - lit > 90 && video.readyState > 1) {
      lit = performance.now();
      if (reel === "v12") glow.drawImage(video, 0, 0, 40, 28);
      else {
        glow.fillRect(0, 0, 40, 28);
        if (shown < CUT) glow.drawImage(video, 652, 50, 628, 928, 10, 0, 20, 28);
        else glow.drawImage(video, 300, 50, 1320, 930, 0, 0, 40, 28);
      }
    }
  }
  function roll() {
    follow();
    if (!video.paused) requestAnimationFrame(roll);
  }
  function paint() {
    const { sound: has, note } = reels[reel];
    panel.classList.toggle("playing", !video.paused);
    $("#film-play").setAttribute(
      "aria-label",
      video.paused ? t("Play", "播放") : t("Pause", "暂停"),
    );
    sound.disabled = !has;
    sound.setAttribute("aria-pressed", has && !video.muted);
    $("#film-sound-label").textContent = !has
      ? t("Silent film", "此片无声")
      : video.muted
        ? t("Turn sound on", "开启原声")
        : t("Sound is on", "原声已开");
    put($("#film-note"), t(...note));
    all("#chapters li span").forEach((el, i) => {
      el.textContent = t(reels[reel].marks[i][2], reels[reel].marks[i][3]);
    });
    follow();
  }
  function cut() {
    const { marks, secs } = reels[reel];
    duo.dataset.reel = reel;
    present(0);
    seek.max = secs;
    chapters.style.setProperty("--secs", secs);
    list.innerHTML = marks
      .map(
        ([start], i) =>
          `<li style="--d:${((marks[i + 1]?.[0] ?? secs) - start).toFixed(2)}"><button type="button"><i>${String(i + 1).padStart(2, "0")}</i><span></span></button></li>`,
      )
      .join("");
    all("button", list).forEach((button, i) => {
      button.onclick = () => {
        playClick(620, 0.014, 0.04);
        hold = false;
        video.currentTime = marks[i][1];
        video.play().catch(() => {});
      };
    });
    for (const button of all(".cinema .reels button"))
      button.setAttribute("aria-pressed", button.dataset.reel === reel);
    paint();
  }
  function load(name) {
    if (name === reel) return;
    reel = name;
    video.removeAttribute("poster");
    video.src = reels[name].src;
    cut();
  }
  const toggle = () => {
    playClick(480, 0.016, 0.05);
    hold = !video.paused;
    if (video.paused) video.play().catch(() => {});
    else video.pause();
  };
  $("#film-play").onclick = toggle;
  $("#film-hit").onclick = toggle;
  sound.onclick = () => {
    video.muted = !video.muted;
    if (!video.muted) {
      hold = false;
      video.play().catch(() => {});
    }
    paint();
  };
  for (const button of all(".cinema .reels button"))
    button.onclick = () => {
      playClick(560, 0.016, 0.045);
      load(button.dataset.reel);
      hold = false;
      video.play().catch(() => {});
    };
  seek.addEventListener("input", () => {
    if (!scrubbing) {
      scrubbing = true;
      seek.dataset.resume = video.paused ? "" : "1";
      video.pause();
    }
    video.currentTime = Math.min(+seek.value, reels[reel].secs - 0.05);
    follow();
  });
  seek.addEventListener("change", () => {
    scrubbing = false;
    if (seek.dataset.resume) video.play().catch(() => {});
  });
  for (const type of ["play", "pause", "volumechange"])
    video.addEventListener(type, paint);
  video.addEventListener("play", roll);
  video.addEventListener("seeked", follow);
  video.addEventListener("loadeddata", follow);
  video.addEventListener("ended", () => {
    if (!video.muted) return;
    video.currentTime = 0;
    video.play().catch(() => {});
  });
  watch(
    duo,
    (now) => {
      visible = now;
      if (!now) video.pause();
      else if (!hold) video.play().catch(() => {});
    },
    0.3,
  );
  document.addEventListener("visibilitychange", () => {
    if (document.hidden) video.pause();
    else if (visible && !hold) video.play().catch(() => {});
  });
  cut();
  onTranslate.push(paint);
  return {
    // Called from a click, so the browser lets the sound through.
    start() {
      load("v12");
      hold = false;
      video.muted = false;
      video.currentTime = 0;
      video.play().catch(() => {});
      // Bring the phone and its controls into view together.
      const top = $(".cinema-stage").getBoundingClientRect().top - 68,
        end = panel.getBoundingClientRect().bottom - innerHeight + 24;
      scrollBy({
        top: end > top ? top : (top + end) / 2,
        behavior: still.matches ? "auto" : "smooth",
      });
    },
  };
})();
$("#hero-film").onclick = film.start;

/* ---- 4. Lightbox ---------------------------------------------------- */
const viewer = $("#viewer");
{
  const plates = all("#plates .plate"),
    picture = $("#lb-img");
  let at = 0;
  function show(index, from) {
    at = (index + plates.length) % plates.length;
    const img = $("img", plates[at]);
    picture.src = img.src;
    picture.alt = img.alt;
    put($("#lb-title"), $("h3", plates[at]).textContent);
    put($("#lb-sub"), $("figcaption p", plates[at]).textContent);
    $("#lb-count").textContent = `${at + 1} / ${plates.length}`;
    for (const step of [1, plates.length - 1])
      new Image().src = $("img", plates[(at + step) % plates.length]).src;
    if (!viewer.open) {
      // The page cannot scroll behind the viewer. Fill in for its scrollbar.
      document.body.style.paddingRight = `${innerWidth - document.documentElement.clientWidth}px`;
      viewer.showModal();
    }
    if (still.matches) return;
    if (from) {
      // Lift the picture off the page from where it lies.
      const a = from.getBoundingClientRect(),
        b = picture.getBoundingClientRect();
      picture.animate(
        [
          {
            transform: `translate(${a.x + a.width / 2 - b.x - b.width / 2}px, ${a.y + a.height / 2 - b.y - b.height / 2}px) scale(${a.width / (b.width || a.width)})`,
          },
          { transform: "none" },
        ],
        { duration: 480, easing: "cubic-bezier(.2,.8,.2,1)" },
      );
    } else
      picture.animate([{ opacity: 0.2 }, { opacity: 1 }], {
        duration: 260,
        easing: "ease-out",
      });
  }
  plates.forEach((plate, i) => {
    $("button", plate).onclick = () => show(i, $("img", plate));
  });
  $("#lb-close").onclick = () => viewer.close();
  $("#lb-prev").onclick = () => show(at - 1);
  $("#lb-next").onclick = () => show(at + 1);
  viewer.addEventListener("click", (e) => {
    if (e.target === viewer || e.target.matches(".viewer-plate, .viewer-bar"))
      viewer.close();
  });
  viewer.addEventListener("close", () => {
    document.body.style.paddingRight = "";
    $("button", plates[at]).focus({ preventScroll: true });
  });
  document.addEventListener("keydown", (e) => {
    if (!viewer.open) return;
    if (e.key === "ArrowLeft") show(at - 1);
    else if (e.key === "ArrowRight") show(at + 1);
  });
  let swipe = null;
  viewer.addEventListener("pointerdown", (e) => (swipe = e.clientX));
  viewer.addEventListener("pointerup", (e) => {
    if (e.pointerType === "touch" && swipe !== null) {
      const d = e.clientX - swipe;
      if (Math.abs(d) > 50) show(at - Math.sign(d));
    }
    swipe = null;
  });
  // Once pinched in, a finger moves the picture again.
  const lens = window.visualViewport;
  lens?.addEventListener("resize", () =>
    viewer.classList.toggle("zoomed", lens.scale > 1.05),
  );
}

/* ---- 5a. Big Bang --------------------------------------------------- */
{
  const body = $("#bb-body"),
    input = $("#bb-input"),
    count = $("#bb-count");
  const icons = {
    search: '<circle cx="10.5" cy="10.5" r="6"/><path d="m15 15 5 5"/>',
    every: '<path d="M4 8V4h4M16 4h4v4M20 16v4h-4M8 20H4v-4M9 12.2l2.2 2.2L15.5 10"/>',
    copy: '<path d="M8 8V4.5h11.5V16H16"/><path d="M4.5 8H16v11.5H4.5z"/>',
    done: '<path d="m5 12.5 4.6 4.6L19 7.5"/>',
    clear: '<path d="m7 7 10 10M17 7 7 17"/>',
  };
  const svg = (name) => `<svg viewBox="0 0 24 24">${icons[name]}</svg>`;

  // Words the browser's dictionary splits in the wrong place.
  const known =
    /(母公司|子公司|锤子科技|闪念胶囊|大爆炸|免越狱|热启动|冷启动|实力派|离线|输赢|跑(?=起来))/;
  const atoms = /\p{Script=Han}+|[\p{L}\p{M}]+(?:['’][\p{L}]+)*|\d+|\s+|./gu;
  function tokenize(line) {
    const words = [];
    for (const part of line.split(known)) {
      if (!part) continue;
      if (known.test(part)) words.push(part);
      else if (splitter)
        for (const { segment } of splitter.segment(part))
          words.push(...(segment.match(atoms) ?? []));
      else
        for (const atom of part.match(atoms) ?? [])
          words.push(...(/\p{Script=Han}/u.test(atom) ? atom : [atom]));
    }
    return words;
  }

  let text = "",
    flash;
  const pressed = (tile) => tile.getAttribute("aria-pressed") === "true";
  function tally(message) {
    clearTimeout(flash);
    const n = text.replace(/\s/g, "").length;
    count.textContent = message ?? t(`${n} characters`, `共 ${n} 字`);
    if (message) flash = setTimeout(tally, 1500);
  }
  function picked(tray) {
    // Neighbours keep the spacing they had. Jumps between Latin words get one.
    let out = "",
      before = null;
    for (const tile of all(".tile", tray)) {
      if (!pressed(tile)) continue;
      const word = tile.textContent;
      if (before) {
        const touching = before.nextElementSibling === tile;
        const latin = /\w$/.test(out) && /^\w/.test(word);
        out += touching ? (tile.dataset.gap ?? "") : latin ? " " : "";
      }
      out += word;
      before = tile;
    }
    return out;
  }
  function keys(tray) {
    const on = all(".tile", tray).some(pressed);
    if (on === tray.classList.contains("on")) return;
    tray.classList.toggle("on", on);
    all(".keys", tray).forEach((el) => el.remove());
    if (!on) return;
    tray.insertAdjacentHTML(
      "beforeend",
      `<div class="keys a"><button type="button" class="round" data-do="search" aria-label="${t("Search the web", "搜索")}">${svg("search")}</button><button type="button" class="round" data-do="every" aria-label="${t("Select all", "全选")}">${svg("every")}</button></div>
       <div class="keys b"><button type="button" class="round" data-do="copy" aria-label="${t("Copy", "复制")}">${svg("copy")}</button></div>
       <div class="keys c"><button type="button" class="round" data-do="clear" aria-label="${t("Clear selection", "取消选择")}">${svg("clear")}</button></div>`,
    );
  }
  function press(tile, on) {
    if (pressed(tile) === on) return;
    tile.setAttribute("aria-pressed", on);
    playClick(on ? 760 : 520, 0.014, 0.045);
    keys(tile.parentElement);
  }
  function bang(next, loud = true) {
    text = next.trim();
    const lines = text.match(/[^。！？!?\n]+[。！？!?]*/g) ?? [];
    body.replaceChildren(
      ...lines.map((line) => {
        const tray = document.createElement("div");
        tray.className = "tray";
        let gap = "";
        for (const word of tokenize(line.trim())) {
          if (!word.trim()) {
            gap = " ";
            continue;
          }
          const tile = document.createElement("button");
          tile.type = "button";
          tile.className = "tile";
          tile.textContent = word;
          tile.dataset.gap = gap;
          tile.setAttribute("aria-pressed", "false");
          tray.append(tile);
          gap = "";
        }
        return tray;
      }),
    );
    tally();
    if (!loud) return;
    playClick(210, 0.07, 0.11);
    if (still.matches) return;
    const centre = body.getBoundingClientRect();
    const cx = centre.x + centre.width / 2,
      cy = centre.y + centre.height / 2;
    for (const tile of all(".tile", body)) {
      const r = tile.getBoundingClientRect();
      const dx = cx - r.x - r.width / 2,
        dy = cy - r.y - r.height / 2;
      tile.animate(
        [
          {
            opacity: 0,
            transform: `translate(${dx * 0.86}px, ${dy * 0.86}px) scale(.45) rotate(${((dx % 23) - 11).toFixed(1)}deg)`,
          },
          { opacity: 1, offset: 0.3 },
          { opacity: 1, transform: "none" },
        ],
        {
          duration: 460 + Math.hypot(dx, dy) * 0.5,
          easing: "cubic-bezier(.18,1.45,.42,1)",
          fill: "backwards",
        },
      );
    }
  }

  // Press a tile, or sweep across several as on the phone.
  let sweep = null;
  body.addEventListener("pointerdown", (e) => {
    const tile = e.target.closest(".tile");
    sweep = tile && !e.button ? { tile, on: !pressed(tile), moved: false } : null;
    if (tile?.hasPointerCapture?.(e.pointerId))
      tile.releasePointerCapture(e.pointerId);
  });
  body.addEventListener("pointermove", (e) => {
    if (!sweep || !e.buttons) return;
    const tile = document
      .elementFromPoint(e.clientX, e.clientY)
      ?.closest("#bb-body .tile");
    if (!tile || (tile === sweep.tile && !sweep.moved)) return;
    sweep.moved = true;
    press(sweep.tile, sweep.on);
    press(tile, sweep.on);
  });
  body.addEventListener("click", async (e) => {
    const tile = e.target.closest(".tile");
    if (tile) {
      if (!sweep?.moved) press(tile, !pressed(tile));
      sweep = null;
      return;
    }
    const key = e.target.closest("[data-do]");
    if (!key) return;
    const tray = key.closest(".tray"),
      words = picked(tray);
    playClick(430, 0.018, 0.055);
    if (key.dataset.do === "clear" || key.dataset.do === "every") {
      const on = key.dataset.do === "every";
      for (const el of all(".tile", tray)) el.setAttribute("aria-pressed", on);
      keys(tray);
    } else if (key.dataset.do === "search")
      open(
        "https://www.bing.com/search?q=" + encodeURIComponent(words),
        "_blank",
        "noopener",
      );
    else {
      try {
        await navigator.clipboard.writeText(words);
        key.innerHTML = svg("done");
        tally(t("Copied", "已复制"));
        setTimeout(() => (key.innerHTML = svg("copy")), 1500);
      } catch {
        tally(t("The browser blocked copying", "浏览器不允许复制"));
      }
    }
  });
  $("#bb-go").onclick = () => bang(input.value);
  input.addEventListener("keydown", (e) => {
    if (e.key === "Enter" && !e.isComposing) bang(input.value);
  });
  input.addEventListener("input", (e) => {
    if (!e.isComposing) bang(input.value, false);
  });
  input.addEventListener("compositionend", () => bang(input.value, false));
  for (const button of all(".bb-preset"))
    button.onclick = () => {
      input.value = button.dataset.text;
      bang(input.value);
    };
  input.value = $(".bb-preset").dataset.text;
  bang(input.value, false);
  // Start the way the capture looks: two words already chosen.
  for (const tile of all(".tile", body))
    if (/^[母子]公司$/.test(tile.textContent))
      tile.setAttribute("aria-pressed", "true");
  if (body.firstChild) keys(body.firstChild);
  onTranslate.push(() => {
    tally();
    input.setAttribute("aria-label", t("Sentence to split", "要拆开的句子"));
    $("#bb-go").setAttribute("aria-label", t("Big Bang", "大爆炸"));
    for (const tray of all(".tray.on", body)) {
      tray.classList.remove("on");
      keys(tray);
    }
  });
}

/* ---- 5b. Chronograph ------------------------------------------------ */
{
  const END = 304.66,
    SPEED = 10;
  const ring = (r, n, draw) =>
    Array.from({ length: n }, (_, i) => draw(i, (360 / n) * i, r)).join("");
  $("#dial").innerHTML = `<svg viewBox="-100 -100 200 200">
    <defs>
      <linearGradient id="d-ring" x1="0" y1="0" x2="0" y2="1"><stop stop-color="#fff"/><stop offset=".5" stop-color="#ececea"/><stop offset="1" stop-color="#c9c7c3"/></linearGradient>
      <radialGradient id="d-face" cx=".42" cy=".3" r=".85"><stop stop-color="#2c2d30"/><stop offset="1" stop-color="#121214"/></radialGradient>
      <linearGradient id="d-sub" x1="0" y1="0" x2="0" y2="1"><stop stop-color="#101012"/><stop offset="1" stop-color="#1f2022"/></linearGradient>
    </defs>
    <circle r="99" fill="url(#d-ring)" stroke="none"/>
    <circle r="89" fill="#0a0a0b" stroke="#8f8d89" stroke-width=".8"/>
    <circle r="87.4" fill="url(#d-face)" stroke="none"/>
    ${ring(0, 60, (i, a) => `<path d="M0-82V${i % 5 ? -77.5 : -72}" transform="rotate(${a})" stroke="${i % 5 ? "#8c8b88" : "#f5f4f0"}" stroke-width="${i % 5 ? 0.8 : 2}" stroke-linecap="butt"/>`)}
    ${[60, 15, 30, 45].map((n, i) => `<text x="${[0, 60, 0, -60][i]}" y="${[-54, 4.4, 0, 4.4][i]}" font-size="12.5" text-anchor="middle" fill="#f5f4f0" stroke="none" ${n === 30 ? 'visibility="hidden"' : ""}>${n}</text>`).join("")}
    <g transform="translate(0 38)">
      <circle r="25" fill="url(#d-sub)" stroke="#000" stroke-width=".8"/>
      ${ring(0, 30, (i, a) => `<path d="M0-22.5V${i % 5 ? -20.8 : -18.6}" transform="rotate(${a})" stroke="${i % 5 ? "#6f6e6b" : "#d4cfc5"}" stroke-width="${i % 5 ? 0.5 : 1}" stroke-linecap="butt"/>`)}
      ${[0, 1, 2, 3, 4, 5].map((n) => `<text x="${(13.4 * Math.sin((n * Math.PI) / 3)).toFixed(1)}" y="${(-13.4 * Math.cos((n * Math.PI) / 3) + 2).toFixed(1)}" font-size="5.6" text-anchor="middle" fill="#9a9892" stroke="none">${n || 6}</text>`).join("")}
      <path id="hand-m" d="M0 5V-16" stroke="#f5f4f0" stroke-width="1.5"/><circle r="1.9" fill="#f5f4f0" stroke="none"/>
    </g>
    <g id="hand-s"><path d="M0 20V-80" stroke="var(--crimson)" stroke-width="1.5"/><path d="M0 20V9" stroke="var(--crimson)" stroke-width="4.4"/></g>
    <circle r="4.6" fill="var(--crimson)" stroke="none"/><circle r="1.5" fill="#f3efe8" stroke="none"/>
  </svg>`;
  const key = $("#race-start"),
    clock = $("#race-clock");
  const lanes = all(".lane").map((row) => ({
    row,
    to: +$("[data-s]", row).dataset.s,
    val: $("[data-s]", row),
  }));
  let started = 0,
    second = 0;
  function show(time) {
    digits(clock, time.toFixed(2));
    $("#hand-s").setAttribute("transform", `rotate(${(time * 6) % 360})`);
    $("#hand-m").setAttribute("transform", `rotate(${time})`);
    for (const lane of lanes) {
      const done = time >= lane.to;
      if (started && done && !lane.done) playClick(880, 0.05, 0.09);
      lane.done = done;
      $("i", lane.row).style.setProperty("--t", time);
      digits(lane.val, Math.min(time, lane.to).toFixed(2));
    }
  }
  function run(now) {
    if (!started) return;
    const time = ((now - started) / 1000) * SPEED;
    if (Math.floor(now / 1000) !== second) {
      second = Math.floor(now / 1000);
      playClick(1500, 0.006, 0.02);
    }
    if (time >= END) return stop();
    show(Math.max(0, time));
    requestAnimationFrame(run);
  }
  function stop() {
    show(END);
    started = 0;
    label();
  }
  function label() {
    key.setAttribute("aria-pressed", started > 0);
    key.setAttribute(
      "aria-label",
      started
        ? t("Stop the replay", "停止重放")
        : t("Replay the three boots", "重放三次启动"),
    );
  }
  key.onclick = () => {
    playClick(300, 0.03, 0.1);
    if (started) return stop();
    started = performance.now();
    lanes.forEach((lane) => (lane.done = false));
    label();
    requestAnimationFrame(run);
  };
  show(END);
  onTranslate.push(label);
}

/* ---- 6. The container, and the phone that demonstrates it ----------- */
const features = [
  [
    "Native arm64",
    "原生 arm64",
    "Guest code runs on the phone's own CPU inside a regular app. Uninstall the app and the container goes with it.",
    "容器里的代码直接跑在手机 CPU 上，外面只是一个普通应用。卸载应用，容器也就没了。",
  ],
  [
    "Adaptive display",
    "屏幕自适应",
    "The guest takes the screen's proportions and density, including cutouts and both sides of a foldable.",
    "画面跟着屏幕的比例和密度走，挖孔屏和折叠屏的内外屏都能适配。",
  ],
  [
    "Controls that tuck away",
    "可收起的控制栏",
    "Hide the navigation bar for a full screen. A foreground service keeps the guest running, and its notification stops it.",
    "收起导航栏就是全屏。前台服务让容器留在后台，点通知即可停止。",
  ],
  [
    "Streamed unpacking",
    "流式解包",
    "The app reads and verifies the rootfs in order, without mapping the whole archive into memory.",
    "按顺序读取并校验 rootfs，不必把整个压缩包映射进内存。",
  ],
  [
    "Memory and process limits",
    "内存与进程守护",
    "A watchdog tracks physical memory (PSS) and keeps the process count under the cap that Android 12 introduced.",
    "守护程序盯着实际内存占用（PSS），并把进程数压在 Android 12 起设的上限之内。",
  ],
  [
    "Staged diagnostics",
    "分阶段诊断",
    "Start one stage at a time, then read last_trace.log to see how far the system got.",
    "逐个阶段启动，再看 last_trace.log，就知道系统走到了哪一步。",
  ],
];
const layers = [
  [
    "mobile",
    "Host Android app",
    "宿主 Android 应用",
    "Displays frames, relays touch and key input, and manages the container's lifecycle.",
    "显示画面，转发触控与按键事件，管理容器生命周期。",
    "SurfaceView · JNI",
  ],
  [
    "cube",
    "smtrt runtime",
    "smtrt 运行时",
    "Loads guest binaries, intercepts selected calls with Seccomp, and provides Binder and a virtual file system in user space.",
    "加载客户系统程序，用 Seccomp 拦截指定调用，在用户态提供 Binder 和虚拟文件系统。",
    "Seccomp · Binder · VFS",
  ],
  [
    "layers",
    "Virtual HALs and Android 17",
    "虚拟 HAL 与 Android 17",
    "Share display buffers with the host. SwiftShader renders Vulkan graphics in software.",
    "通过共享缓冲区把画面交给宿主。SwiftShader 用软件渲染 Vulkan 图形。",
    "Composer3 · SwiftShader",
  ],
];
const index = [
  ["home", "Home", "桌面"],
  ["left", "Widgets", "小组件"],
  ["sidebar", "One Step", "一步"],
  ["bang", "Big Bang", "大爆炸"],
  ["chosen", "Word picking", "选词"],
  ["pill", "Idea Pills", "闪念胶囊"],
  ["notes", "Notes", "便签"],
  ["list", "Note list", "便签列表"],
  ["calculator", "Calculator", "计算器"],
  ["player", "Music", "音乐"],
  ["recorder", "Recorder", "录音机"],
  ["world-clock", "World clock", "世界时钟"],
  ["clk", "Alarms", "闹钟"],
  ["stopwatch", "Stopwatch", "秒表"],
  ["timer", "Timer", "计时器"],
  ["compass", "Compass", "指南针"],
  ["weather", "Weather", "天气"],
  ["forecast", "Forecast", "天气预报"],
  ["calendar", "Calendar", "日历"],
  ["month", "Month", "月视图"],
  ["camera", "Camera", "相机"],
  ["gallery", "Gallery", "相册"],
  ["phone", "Phone", "电话"],
  ["contacts", "Contacts", "联系人"],
  ["messages", "Messages", "信息"],
  ["talk", "Conversation", "对话"],
  ["search", "Browser", "浏览器"],
  ["files", "Files", "文件"],
  ["set", "Settings", "设置"],
  ["network", "Network", "网络"],
];

// The drawing beside the three layers: the same three, pulled apart.
function exploded() {
  const C = Math.cos(Math.PI / 6);
  const iso = (x, y, z) => [(x - y) * C, (x + y) / 2 - z];
  const path = (points) =>
    "M" + points.map((p) => p.map((n) => n.toFixed(1)).join(" ")).join("L") + "Z";
  const slab = (x, y, w, h, r, z) => {
    const points = [];
    [[x + w - r, y + r, -90], [x + w - r, y + h - r, 0], [x + r, y + h - r, 90], [x + r, y + r, 180]].forEach(
      ([cx, cy, from]) => {
        for (let i = 0; i <= 6; i++)
          points.push(iso(cx + r * Math.cos(rad(from + i * 15)), cy + r * Math.sin(rad(from + i * 15)), z));
      },
    );
    return points;
  };
  function hull(points) {
    points.sort((a, b) => a[0] - b[0] || a[1] - b[1]);
    const side = (list) => {
      const out = [];
      for (const p of list) {
        while (
          out.length > 1 &&
          (out.at(-1)[0] - out.at(-2)[0]) * (p[1] - out.at(-2)[1]) -
            (out.at(-1)[1] - out.at(-2)[1]) * (p[0] - out.at(-2)[0]) <= 0
        )
          out.pop();
        out.push(p);
      }
      return out.slice(0, -1);
    };
    return [...side(points), ...side([...points].reverse())];
  }
  const W = 150, L = 232, D = 11;
  const plate = (z, top, edge) =>
    `<path d="${path(hull([...slab(0, 0, W, L, 20, z), ...slab(0, 0, W, L, 20, z - D)]))}" fill="${edge}" stroke="#1a1917" stroke-width="1"/><path d="${path(slab(0, 0, W, L, 20, z))}" fill="${top}" stroke="#1a1917" stroke-width="1"/>`;
  const line = (a, b, more = "") =>
    `<path d="M${a.map((n) => n.toFixed(1)).join(" ")}L${b.map((n) => n.toFixed(1)).join(" ")}" ${more}/>`;
  const Z = [250, 125, 0];
  const guides = [[20, 6], [W - 6, 20], [W - 20, L - 6], [6, L - 20]];
  const between = (from, to) =>
    guides
      .map(([x, y]) => line(iso(x, y, Z[from] - D), iso(x, y, Z[to]), 'stroke="#1a1917" stroke-width=".8" stroke-dasharray="3 4" opacity=".55"'))
      .join("");

  // Bottom: Android's launcher grid. Middle: the runtime. Top: the host app.
  const shade = ["#3a3e42", "#2f3338", "#44484b", "#353a40", "#2c3034"];
  const cells = Array.from({ length: 24 }, (_, i) => {
    const x = 9 + (i % 4) * 33.4, y = 12 + Math.floor(i / 4) * 35;
    return `<path d="${path(slab(x, y, 31.4, 33, 1.5, Z[2]))}" fill="${shade[(i * 7 + (i >> 2)) % 5]}" stroke="none"/>`;
  }).join("");
  const chip = (x, y, w, h, z, fill) =>
    `<path d="${path(hull([...slab(x, y, w, h, 5, z + 7), ...slab(x, y, w, h, 5, z)]))}" fill="#9a8f7c" stroke="#1a1917" stroke-width=".8"/><path d="${path(slab(x, y, w, h, 5, z + 7))}" fill="${fill}" stroke="#1a1917" stroke-width=".8"/>`;
  const wire = (...points) =>
    `<path d="M${points.map(([x, y]) => iso(x, y, Z[1]).map((n) => n.toFixed(1)).join(" ")).join("L")}" stroke="#8a7f6c" stroke-width="1.2"/>`;
  const wires =
    [28, 42, 56].map((x, i) => wire([x, 10], [x, 40 + i * 8], [52 + i * 9, 62 + i * 6], [52 + i * 9, 90])).join("") +
    [122, 108, 94].map((x, i) => wire([x, L - 10], [x, L - 40 - i * 8], [98 - i * 9, L - 62 - i * 6], [98 - i * 9, L - 90])).join("") +
    [86, 100, 114, 128, 142].map((y) => wire([10, y], [46, y])).join("") +
    [90, 104, 118, 132, 146].map((y) => wire([104, y], [140, y])).join("");
  const heart = iso(75, 116, Z[1] + 7);
  const stroke = (x1, y1, x2, y2, w = 2) =>
    line(iso(x1, y1, Z[0]), iso(x2, y2, Z[0]), `stroke="#f4f0e8" stroke-width="${w}" opacity=".85"`);
  const host =
    `<path d="${path(slab(7, 7, W - 14, L - 14, 14, Z[0]))}" fill="#1f2022" stroke="none"/>` +
    stroke(60, 16, 90, 16, 2.2) + stroke(56, L - 14, 94, L - 14, 2.2) +
    `<path d="${path(slab(24, 64, W - 48, W - 48, 51, Z[0]))}" fill="#111113" stroke="#55534e" stroke-width=".8"/><path d="${path(slab(51, 91, 48, 48, 24, Z[0]))}" fill="#d93829" stroke="none"/><path d="${path(slab(71, 111, 8, 8, 4, Z[0]))}" fill="#f4f0e8" stroke="none"/>` +
    stroke(30, 190, 120, 190, 1.6) + stroke(30, 190, 74, 190, 3.2);
  const tags = [t("Host app", "宿主应用"), "smtrt", "Android 17"];
  const label = (i) => {
    const from = iso(W, 46, Z[i] - D / 2), y = from[1];
    return `${line([from[0] + 5, y], [170, y], 'stroke="#1a1917" stroke-width=".8"')}<circle cx="${from[0] + 4}" cy="${y}" r="2.6" fill="#1a1917" stroke="#f4f0e8" stroke-width="1.2"/><text x="177" y="${y + 4.6}" font-size="13.5" fill="#1a1917" stroke="none">${tags[i]}</text>`;
  };
  $("#exploded").innerHTML = `<svg viewBox="-214 -262 470 474">
    ${plate(Z[2], "#25282b", "#17191b")}${cells}${between(1, 2)}
    ${plate(Z[1], "#e6dcc8", "#b9ac93")}${wires}${chip(46, 84, 58, 64, Z[1], "#2a2825")}<circle cx="${heart[0]}" cy="${heart[1]}" r="3.4" fill="#d93829" stroke="none"/>${between(0, 1)}
    ${plate(Z[0], "#cfc8ba", "#8d8678")}${host}
    ${[0, 1, 2].map(label).join("")}
  </svg>`;
}

let tab = -1;
const tabs = all(".tabs button");
function showTab(index) {
  tab = index;
  $("#container").hidden = index < 0;
  $("#art").hidden = index >= 0;
  const home = index < 0 && current === "home";
  $("#switcher span").textContent = home
    ? t("Open the container panel", "打开容器控制面板")
    : t("Back to Home", "回到桌面");
  $("#switcher use").setAttribute("href", home ? "#cube" : "#house");
  tabs.forEach((button, i) => button.setAttribute("aria-pressed", i === index));
  all(".panel").forEach((panel, i) => (panel.hidden = i !== index));
  $(".title").textContent = [
    t("Container Control", "容器控制"),
    t("Architecture", "系统架构"),
    t("Devices", "机型兼容性"),
  ][index];
  for (const button of all("#index button"))
    button.setAttribute(
      "aria-current",
      index < 0 && button.dataset.app === current,
    );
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
      : t(`${n} of 4 minimum requirements met`, `最低要求共 4 项，已满足 ${n} 项`);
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
    t("Off", "未启动"),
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
  if (!boot || document.hidden || still.matches) return;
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

// Keep the page's own styles out of the original artboards.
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

const phone = $("#phone");
if (preference("phone-theme") === "dark") phone.dataset.theme = "dark";
$("#index").innerHTML = index
  .map(([app]) => `<li><button type="button" data-app="${app}"></button></li>`)
  .join("");
$("#index").onclick = (e) => {
  const button = e.target.closest("button");
  if (!button) return;
  playClick(680, 0.014, 0.04);
  openApp(button.dataset.app);
  const box = phone.getBoundingClientRect(),
    seen = Math.min(box.bottom, innerHeight) - Math.max(box.top, 56);
  if (seen < box.height / 2)
    phone.scrollIntoView({
      block: "center",
      behavior: still.matches ? "auto" : "smooth",
    });
};

$("#switcher").onclick = () => {
  if (retry) return openApp(retry);
  if (tab < 0 && current === "home") {
    revision++;
    showTab(0);
  } else openApp("home");
};
document.addEventListener("keydown", (event) => {
  if (event.key === "Escape" && !viewer.open) openApp("home");
});
async function openApp(name) {
  retry = null;
  const request = ++revision;
  const mode = phone.dataset.theme === "dark" ? "night" : "day";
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
    const dark = phone.dataset.theme === "dark";
    display.lastElementChild.outerHTML = `<span class="sw ${dark ? "on" : ""}"></span>`;
    action(display, "Dark mode", () => {
      phone.dataset.theme = dark ? "light" : "dark";
      preference("phone-theme", phone.dataset.theme);
      openApp("set");
    });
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
    (btn) =>
      (btn.onclick = () => {
        playClick(btn.textContent === "=" ? 520 : 720, 0.015, 0.045);
        press(btn.textContent);
      }),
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
  if (!still.matches) {
    vinyl.style.animation = "spin 1.8s linear infinite";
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

/* ---- 7. Engineering ------------------------------------------------- */
// 84 × 17, or 42 × 34 on a phone. Either way it is 1,428 cells, in the
// graphite of the empty cells on Smartisan's home screen.
{
  const canvas = $("#field"),
    ctx = canvas.getContext("2d"),
    tones = [[46, 50, 54], [39, 42, 47], [58, 62, 64], [43, 46, 54], [52, 56, 59], [36, 39, 43]];
  const cells = Array.from({ length: 1428 }, (_, i) => {
    const n = Math.abs(Math.sin(i * 12.9898 + 4.1414) * 43758.5453) % 1;
    return { tone: tones[Math.floor(n * tones.length)], lift: n > 0.962 ? 20 : 0, heat: 0 };
  });
  let columns = 84,
    size = 10,
    raf = 0,
    wave = null,
    pointer = null;
  function paint(now = 0) {
    raf = 0;
    let busy = false;
    const rows = 1428 / columns,
      light = getComputedStyle(document.documentElement).getPropertyValue("--titan");
    const glow = /^#/.test(light.trim())
      ? [1, 3, 5].map((i) => parseInt(light.trim().slice(i, i + 2), 16))
      : [212, 207, 197];
    if (wave !== null) {
      wave.start ??= now;
      wave.x = ((now - wave.start) / 1500) * (columns + 14);
      if (wave.x > columns + 14) wave = null;
      else busy = true;
    }
    ctx.clearRect(0, 0, canvas.width, canvas.height);
    for (let i = 0; i < 1428; i++) {
      const cell = cells[i],
        x = i % columns,
        y = Math.floor(i / columns);
      let target = 0;
      if (wave) target = Math.max(0, 1 - Math.abs(wave.x - x - (y % 3) * 0.8) / 4);
      if (pointer) target = Math.max(target, 1 - Math.hypot(pointer[0] - x - 0.5, pointer[1] - y - 0.5) / 4.2);
      cell.heat += (target - cell.heat) * (target > cell.heat ? 0.5 : 0.07);
      if (cell.heat > 0.01) busy = true;
      else cell.heat = 0;
      const h = cell.heat * 0.85;
      const rgb = cell.tone.map((c, k) => Math.round((c + cell.lift) * (1 - h) + glow[k] * h));
      const px = Math.round(x * size),
        py = Math.round(y * size),
        w = Math.round((x + 1) * size) - px,
        hgt = Math.round((y + 1) * size) - py;
      ctx.fillStyle = `rgb(${rgb})`;
      ctx.fillRect(px, py, w, hgt);
      ctx.fillStyle = "rgba(255,255,255,.07)";
      ctx.fillRect(px, py, w - 1, 1);
      ctx.fillStyle = "rgba(0,0,0,.42)";
      ctx.fillRect(px + w - 1, py, 1, hgt);
      ctx.fillRect(px, py + hgt - 1, w, 1);
    }
    if (busy) wake();
  }
  const wake = () => (raf ||= requestAnimationFrame(paint));
  new ResizeObserver(([entry]) => {
    const width = entry.contentRect.width,
      dpr = Math.min(2, devicePixelRatio || 1);
    columns = width < 620 ? 42 : 84;
    size = (width / columns) * dpr;
    const w = Math.round(width * dpr),
      h = Math.round((1428 / columns) * size);
    if (canvas.width === w && canvas.height === h) return;
    canvas.width = w;
    canvas.height = h;
    paint();
  }).observe(canvas);
  if (!still.matches) {
    let played = false;
    watch(
      canvas,
      (now) => {
        if (!now || played) return;
        played = true;
        wave = {};
        wake();
      },
      0.6,
    );
    canvas.addEventListener("pointermove", (e) => {
      const box = canvas.getBoundingClientRect();
      pointer = [((e.clientX - box.x) / box.width) * columns, ((e.clientY - box.y) / box.height) * (1428 / columns)];
      wake();
    });
    canvas.addEventListener("pointerleave", () => {
      pointer = null;
      wake();
    });
  }
}

// Build tabs and their copy buttons.
{
  const pair = [$("#tab-ios"), $("#tab-android")];
  function pick(button, focus) {
    for (const other of pair) {
      const on = other === button;
      other.setAttribute("aria-selected", on);
      other.tabIndex = on ? 0 : -1;
      $("#" + other.getAttribute("aria-controls")).hidden = !on;
    }
    if (focus) button.focus();
  }
  pair.forEach((button, i) => {
    button.onclick = () => {
      playClick(560, 0.016, 0.045);
      pick(button);
    };
    button.onkeydown = (e) => {
      if (e.key === "ArrowLeft" || e.key === "ArrowRight") pick(pair[1 - i], true);
    };
  });
}
const copies = all(".copy");
function resetCopies() {
  copies.forEach((button) => {
    clearTimeout(button.reset);
    button.textContent = t("Copy", "复制");
  });
}
copies.forEach((button) => {
  button.onclick = async () => {
    const code = $("#" + button.dataset.copy);
    resetCopies();
    try {
      await navigator.clipboard.writeText(code.textContent);
      button.textContent = t("Copied", "已复制");
    } catch {
      const range = document.createRange();
      range.selectNodeContents(code);
      getSelection().removeAllRanges();
      getSelection().addRange(range);
      button.textContent = t("Selected", "已选中");
    }
    button.reset = setTimeout(resetCopies, 1800);
  };
});

// The header turns to paper while it lies over the paper chapter.
new IntersectionObserver(
  ([entry]) => $(".top").classList.toggle("light", entry.isIntersecting),
  { rootMargin: "-28px 0px -94% 0px" },
).observe($(".paper"));

/* ---- Seven taps on the hammer --------------------------------------- */
{
  const toast = $("#craft-toast");
  let taps = 0,
    idle,
    hide;
  function say(message) {
    toast.textContent = message;
    toast.hidden = false;
    clearTimeout(hide);
    hide = setTimeout(() => (toast.hidden = true), 2600);
  }
  $(".brand").addEventListener("click", (e) => {
    taps++;
    clearTimeout(idle);
    idle = setTimeout(() => (taps = 0), 2200);
    if (taps < 3) return;
    e.preventDefault();
    if (taps < 7) {
      const left = 7 - taps;
      playClick(190 + taps * 34, 0.03, 0.1);
      return say(t(left === 1 ? "One more." : `${left} more.`, `再敲 ${left} 下。`));
    }
    taps = 0;
    const root = document.documentElement;
    if (root.dataset.craft) {
      delete root.dataset.craft;
      playClick(300, 0.04, 0.08);
      say(t("Back to graphite.", "回到石墨。"));
    } else {
      root.dataset.craft = "walnut";
      playClick(130, 0.12, 0.16);
      say(t("Craftsman mode. Walnut and brass.", "工匠模式。胡桃木，黄铜。"));
    }
  });
}

/* ---- Language ------------------------------------------------------- */
const words = all("[data-zh]"),
  spoken = [
    ...all("[data-label]").map((el) => [el, "aria-label", el.dataset.label]),
    ...all("[data-alt]").map((el) => [el, "alt", el.dataset.alt]),
  ].map(([el, name, zh]) => [el, name, el.getAttribute(name), zh]);
for (const el of words) el.dataset.en ??= el.innerHTML;
function translate() {
  const root = document.documentElement;
  root.lang = t("en", "zh-CN");
  document.title = t(
    "Smartisan OS 8.5.2, native on iPhone Duo",
    "Smartisan OS 8.5.2，原生运行在 iPhone Duo 上",
  );
  for (const el of all(".phrased")) el.classList.remove("phrased");
  for (const el of words) el.innerHTML = t(el.dataset.en, el.dataset.zh);
  for (const [el, name, en, zh] of spoken) el.setAttribute(name, t(en, zh));

  $("#list").innerHTML = features
    .map(
      ([en, zh, body, text]) =>
        `<div><dt>${t(en, zh)}</dt><dd>${t(body, text)}</dd></div>`,
    )
    .join("");
  $("#stack").innerHTML = layers
    .map(
      ([, en, zh, body, text, parts]) =>
        `<li><h4>${t(en, zh)}</h4><p>${t(body, text)}</p><small>${parts}</small></li>`,
    )
    .join("");
  $("#mini").innerHTML = layers
    .map(
      ([icon, en, zh, , , parts]) =>
        `<article class="card layer"><svg viewBox="0 0 24 24"><use href="#${icon}"/></svg><div><h3>${t(en, zh)}</h3><p>${parts}</p></div></article>`,
    )
    .join("");
  $("#matrix").innerHTML = all("#device-table tbody tr")
    .slice(0, 2)
    .map(
      (row) =>
        `<div class="row">${row.cells[0].textContent}<small>${row.cells[2].textContent}</small></div>`,
    )
    .join("");
  all("#index button").forEach((button, i) => {
    button.textContent = t(index[i][1], index[i][2]);
  });
  exploded();
  resetCopies();
  showTab(tab);
  statusText();
  check();
  onTranslate.forEach((fn) => fn());
  typeset($("#main"));
}
$("#language").onclick = () => {
  chinese = !chinese;
  preference("lang", t("en", "zh"));
  const url = new URL(location.href);
  url.searchParams.set("lang", t("en", "zh-CN"));
  history.replaceState(null, "", url);
  translate();
};
translate();
openApp("home");
