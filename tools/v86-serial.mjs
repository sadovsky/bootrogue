#!/usr/bin/env node
// Boot web/ring0.iso in v86 under Node and wire its serial port to stdio, so
// the same bot that drives QEMU can drive the browser build:
//
//     tools/bot.py --v86
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const root = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const web = path.join(root, "web");
const { V86 } = await import(path.join(root, ".tools/web32/v86/package/build/libv86.mjs"));
const buf = (f) => {
  const b = fs.readFileSync(path.join(web, f));
  return { buffer: b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength) };
};

const emulator = new V86({
  wasm_path: path.join(web, "v86.wasm"),
  memory_size: 192 * 1024 * 1024,
  vga_memory_size: 2 * 1024 * 1024,
  bios: buf("seabios.bin"),
  vga_bios: buf("vgabios.bin"),
  cdrom: buf(process.argv[2] || "ring0.iso"),
  autostart: true,
});
emulator.add_listener("serial0-output-byte", (b) => process.stdout.write(Buffer.from([b])));
process.stdin.on("data", (d) => emulator.serial0_send(d.toString("latin1")));
process.stdin.on("end", () => process.exit(0));
