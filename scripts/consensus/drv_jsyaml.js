// drv_jsyaml.js — consensus-matrix driver: js-yaml (FAILSAFE schema).
//
// Usage: node drv_jsyaml.js <manifest> <outdir>
// Read canon.h's grammar. The FAILSAFE schema keeps every scalar as its
// text (no typing); js-yaml represents the empty scalar as null, mapped
// back to the empty scalar. Aliases resolve to shared JS values (object
// identity, cycles marked C).
"use strict";

const fs = require("fs");
const path = require("path");

function loadJsYaml() {
  const candidates = [];
  if (process.env.CONSENSUS_JSYAML) candidates.push(process.env.CONSENSUS_JSYAML);
  candidates.push("js-yaml");
  for (const c of candidates) {
    try {
      return require(c);
    } catch (e) {
      /* try next */
    }
  }
  throw new Error("js-yaml not found (set CONSENSUS_JSYAML)");
}

const yaml = loadJsYaml();

function emit(value, active, out) {
  if (value === null || value === undefined) {
    out.push(Buffer.from("S0\n\n", "binary"));
    return;
  }
  if (typeof value === "string") {
    const b = Buffer.from(value, "utf8");
    out.push(Buffer.from(`S${b.length}\n`, "binary"), b, Buffer.from("\n", "binary"));
    return;
  }
  if (Array.isArray(value)) {
    if (active.has(value)) {
      out.push(Buffer.from("C\n", "binary"));
      return;
    }
    active.add(value);
    out.push(Buffer.from("Q\n", "binary"));
    for (const item of value) emit(item, active, out);
    out.push(Buffer.from("QE\n", "binary"));
    active.delete(value);
    return;
  }
  if (typeof value === "object") {
    if (active.has(value)) {
      out.push(Buffer.from("C\n", "binary"));
      return;
    }
    active.add(value);
    out.push(Buffer.from("M\n", "binary"));
    for (const k of Object.keys(value)) {
      emit(String(k), active, out);
      emit(value[k], active, out);
    }
    out.push(Buffer.from("ME\n", "binary"));
    active.delete(value);
    return;
  }
  // FAILSAFE never produces numbers/booleans; any other value is opaque.
  out.push(Buffer.from("U\n", "binary"));
}

function parseCanon(buf) {
  const decoder = new TextDecoder("utf-8", { fatal: true });
  const text = decoder.decode(buf);
  const docs = [];
  yaml.loadAll(text, (d) => docs.push(d), { schema: yaml.FAILSAFE_SCHEMA });
  const out = [];
  for (const doc of docs) {
    out.push(Buffer.from("D\n", "binary"));
    emit(doc, new Set(), out);
    out.push(Buffer.from("DE\n", "binary"));
  }
  return Buffer.concat(out);
}

function main() {
  const [manifest, outdir] = process.argv.slice(2);
  if (!manifest || !outdir) {
    console.error("usage: node drv_jsyaml.js <manifest> <outdir>");
    process.exit(2);
  }
  let total = 0,
    accepted = 0,
    rejected = 0;
  const lines = fs.readFileSync(manifest, "utf8").split("\n");
  for (const line of lines) {
    if (!line) continue;
    const tab = line.indexOf("\t");
    if (tab < 0) continue;
    const key = line.slice(0, tab);
    const file = line.slice(tab + 1);
    total++;
    try {
      const buf = fs.readFileSync(file);
      const canon = parseCanon(buf);
      fs.writeFileSync(path.join(outdir, `${key}.canon`), canon);
      accepted++;
    } catch (e) {
      fs.writeFileSync(path.join(outdir, `${key}.reject`), "");
      rejected++;
    }
  }
  console.error(`drv_jsyaml: ${total} inputs (${accepted} accept, ${rejected} reject)`);
}

main();
