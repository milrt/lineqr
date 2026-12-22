// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// The demo page. Runs lineqr as wasm on every frame of a camera or the drawn example.
"use strict";

const $ = (id) => document.getElementById(id);

// The numbers from demo_info() in wasm.c, in the same order.
const INFO = ["width", "ring", "version", "state", "ringBytes", "codeBytes", "scratch", "finders",
              "find", "grid", "data", "mods", "at", "bits"];
// The first fields of struct frame in frame.h.
const FRAME = ["len", "n", "mode", "next", "finders", "points", "lost", "slips"];
const TRACK = 2;
const MODES = ["Searching for the finder patterns", "Reading the timing patterns", "Reading the modules"];
const ERRORS = { "-1": "the size is wrong or too big for this build",
                 "-2": "the format bits are not readable",
                 "-3": "too many wrong modules", "-4": "the data is damaged or not supported" };

let lib = null;     // the running build
let camera = null;  // the video element if the camera is on
let paused = false;
let frames = 0;     // frame number of the example
let lastText = null;
let lastTime = -1;  // time of the last video frame
let wanted = 0;     // counts load() calls, so we can tell which one is the newest

const view = $("view").getContext("2d");
const modules = $("modules").getContext("2d");
const small = document.createElement("canvas"); // the picture, scaled to the size the reader uses
const smallCtx = small.getContext("2d", { willReadFrequently: true });
const still = matchMedia("(prefers-reduced-motion: reduce)");

async function load(name) {
  const mine = ++wanted;
  const response = await fetch(name + ".wasm");
  if (!response.ok) throw new Error(name + ".wasm: " + response.status);
  const module = await WebAssembly.compile(await response.arrayBuffer());
  // the C library links a few system calls, but the page needs none, so they do nothing
  const imports = {};
  for (const i of WebAssembly.Module.imports(module)) {
    (imports[i.module] ??= {})[i.name] = () => 0;
  }
  const { exports } = await WebAssembly.instantiate(module, imports);
  if (mine !== wanted) return; // the user picked another build in the meantime
  exports._initialize?.();
  const numbers = new Uint32Array(exports.memory.buffer, exports.demo_info(), INFO.length);
  const next = { ...exports, info: Object.fromEntries(INFO.map((k, i) => [k, numbers[i]])) };
  next.demo_reset();
  lib = next;
  small.width = small.height = lib.info.width;
  lastTime = -1;
  showRam();
  if (paused) step(true);
}

function showRam() {
  const { width, ring, state, ringBytes, codeBytes, scratch } = lib.info;
  const total = state + scratch;
  const rows = [
    [`Ring of ${ring} lines, 1 bit per pixel`, ringBytes],
    ["Modules of the code", codeBytes],
    ["Finders, grid and tracker", state - ringBytes - codeBytes],
    ["Work memory for decoding", scratch],
    ["Total for lineqr", total],
    [`For comparison: one ${width} × ${width} gray picture`, width * width],
  ];
  $("ram").replaceChildren(...rows.map(([label, bytes], i) => {
    const row = document.createElement("tr");
    const head = document.createElement("th");
    const cell = document.createElement("td");
    head.scope = "row";
    head.textContent = label;
    cell.textContent = bytes.toLocaleString("en") + " bytes";
    if (i === 4) row.className = "sum";
    row.append(head, cell);
    return row;
  }));
  $("strip").style.height = (100 * total) / (width * width) + "%";
  $("strip-text").textContent = `The yellow strip shows all the RAM lineqr uses, drawn to scale: ` +
    `${total.toLocaleString("en")} bytes, about as much as ${(total / width).toFixed(0)} of the ` +
    `${width} lines of this picture.`;
}

// Puts the next picture into the reader's gray buffer. Returns false if there is none yet.
function pictureNext() {
  const width = lib.info.width;
  if (!camera) {
    lib.demo_example(frames);
    if (!still.matches) frames++;
    return true;
  }
  if (camera.readyState < 2 || camera.currentTime === lastTime) return false;
  lastTime = camera.currentTime;
  const side = Math.min(camera.videoWidth, camera.videoHeight);
  smallCtx.imageSmoothingQuality = "high";
  smallCtx.drawImage(camera, (camera.videoWidth - side) / 2, (camera.videoHeight - side) / 2,
                     side, side, 0, 0, width, width);
  const rgba = smallCtx.getImageData(0, 0, width, width).data;
  const gray = new Uint8Array(lib.memory.buffer, lib.demo_gray(), width * width);
  for (let i = 0, p = 0; i < gray.length; i++, p += 4) {
    gray[i] = (77 * rgba[p] + 150 * rgba[p + 1] + 29 * rgba[p + 2]) >> 8;
  }
  return true;
}

function frameRead() {
  const { info } = lib;
  const at = lib.demo_frame();
  const buffer = lib.memory.buffer;
  const head = new Int32Array(buffer, at, FRAME.length);
  const f = Object.fromEntries(FRAME.map((k, i) => [k, head[i]]));
  f.find = new Int32Array(buffer, at + info.find, 2 * info.finders);
  f.grid = new Int32Array(buffer, at + info.grid, 8);
  f.data = new Uint8Array(buffer, at + info.data, Math.max(f.len, 0));
  f.mods = new Uint8Array(buffer, at + info.mods, f.n * f.n);
  f.at = new Int16Array(buffer, at + info.at, 2 * f.n * f.n);
  f.bits = new Uint8Array(buffer, at + info.bits, (info.width * info.width) / 8);
  return f;
}

function drawPicture(f) {
  const { width } = lib.info;
  const gray = new Uint8Array(lib.memory.buffer, lib.demo_gray(), width * width);
  const image = smallCtx.createImageData(width, width);
  const px = new Uint32Array(image.data.buffer);
  const bits = $("bits").checked;
  for (let i = 0; i < px.length; i++) {
    const v = bits ? ((f.bits[i >> 3] >> (7 - (i & 7))) & 1 ? 0 : 255) : gray[i];
    px[i] = 0xff000000 | (v * 0x010101);
  }
  smallCtx.putImageData(image, 0, 0);

  const size = view.canvas.width;
  const k = size / width;
  view.imageSmoothingEnabled = false;
  view.drawImage(small, 0, 0, size, size);
  view.lineWidth = 3;
  view.strokeStyle = "#ff4d4d";
  view.beginPath();
  for (let i = 0; i < f.find.length && f.find[i] >= 0; i += 2) {
    const x = (f.find[i] / 256) * k;
    const y = (f.find[i + 1] / 256) * k;
    view.moveTo(x - 12, y); view.lineTo(x + 12, y);
    view.moveTo(x, y - 12); view.lineTo(x, y + 12);
  }
  view.stroke();
  if (f.next === TRACK) {
    view.strokeStyle = "#3d8bff";
    view.beginPath();
    for (let i = 0; i < 8; i += 2) view.lineTo((f.grid[i] / 256) * k, (f.grid[i + 1] / 256) * k);
    view.closePath();
    view.stroke();
  }
  view.fillStyle = f.len >= 0 ? "#00d977" : "#ff9d00";
  for (let i = 0; i < f.at.length; i += 2) view.fillRect(f.at[i] * k, f.at[i + 1] * k, 3, 3);
}

function drawModules(f) {
  if (!f.n) return; // keep showing the last one
  const size = modules.canvas.width;
  const cell = Math.floor(size / (f.n + 4));
  const edge = (size - cell * f.n) >> 1;
  modules.fillStyle = "#fff";
  modules.fillRect(0, 0, size, size);
  modules.fillStyle = "#000";
  f.mods.forEach((dark, i) => {
    if (dark) modules.fillRect(edge + (i % f.n) * cell, edge + Math.floor(i / f.n) * cell, cell, cell);
  });
}

function showText(f) {
  let state = MODES[f.mode];
  if (f.n) {
    state = `Version ${(f.n - 17) / 4}, ${f.n} × ${f.n} modules. `;
    state += f.len >= 0 ? `Read ${f.len} bytes.` : `Could not read it: ${ERRORS[f.len]}.`;
  }
  $("state").textContent = state;
  if (f.len > 0) {
    const text = new TextDecoder().decode(f.data);
    if (text !== lastText) $("text").textContent = lastText = text;
  }
}

// again: the user picked a new build while paused, so we only have this one picture.
function step(again) {
  if (!lib || !pictureNext()) return;
  // the reader needs three frames for the first read
  for (let i = 0; i < (again ? 3 : 1); i++) lib.demo_run();
  const f = frameRead();
  drawPicture(f);
  drawModules(f);
  showText(f);
}

function loop() {
  if (!paused) step(false);
  requestAnimationFrame(loop);
}

function cameraOff() {
  camera?.srcObject?.getTracks().forEach((t) => t.stop());
  camera = null;
  lib?.demo_reset();
  $("camera").textContent = "Use my camera";
  $("note").textContent = "This is a drawn example. If you use your camera, the pictures stay in your browser.";
}

function pauseSet(on) {
  paused = on;
  $("pause").textContent = on ? "Resume" : "Pause";
}

async function cameraOn() {
  if (!navigator.mediaDevices?.getUserMedia) {
    $("note").textContent = "This browser gives the page no camera access. Check that you opened it over HTTPS.";
    return;
  }
  $("camera").disabled = true;
  try {
    const stream = await navigator.mediaDevices.getUserMedia({
      audio: false,
      video: { facingMode: "environment", width: { ideal: 1280 }, height: { ideal: 960 } },
    });
    const video = document.createElement("video");
    video.muted = true;
    video.playsInline = true;
    video.srcObject = stream;
    await video.play();
    stream.getVideoTracks()[0].addEventListener("ended", cameraOff);
    camera = video;
    lastTime = -1;
    lib?.demo_reset();
    pauseSet(false);
    $("camera").textContent = "Stop camera";
    $("note").textContent = "Hold a code upright so that it fills about half of the picture. The pictures stay in your browser.";
  } catch (e) {
    $("note").textContent = e.name === "NotAllowedError" ? "The camera is blocked for this page. You can allow it in the site settings of your browser."
      : e.name === "NotFoundError" ? "No camera found."
      : "Could not start the camera: " + e.message;
  }
  $("camera").disabled = false;
}

function pick(name) {
  load(name).catch((e) => { $("note").textContent = "Could not load the reader: " + e.message; });
}

$("camera").addEventListener("click", () => (camera ? cameraOff() : cameraOn()));
$("pause").addEventListener("click", () => pauseSet(!paused));
$("bits").addEventListener("change", () => { if (paused) drawPicture(frameRead()); });
$("presets").addEventListener("change", (e) => pick(e.target.value));

pick(document.querySelector("input[name=preset]:checked").value);
loop();
