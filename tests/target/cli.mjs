#!/usr/bin/env node
// HDPart's command line, on KS 2.04, 3.1 and 3.2 in WinUAE.
// Usage: node tests/target/cli.mjs [ks204 ks31 ks32]     See tests/target/README.md.
//
// Each scenario boots, runs HDPart from a startup-sequence that writes its output and
// return codes to a host directory (LOG:), and is checked from the host: the logs, and
// the hardfile byte by byte, so a write outside the intended fields fails the test.
//   commands: boots from a directory, with a card whose table rdbtool made. LIST, SHOW,
//             SET, the refusals and BOOTPRI.
//   reboot:   boots from the card's DH0 and runs BOOTPRI DH0=2 DH1=0 REBOOT, which
//             changes the disk it booted from. It must reboot exactly once.
import { copyFileSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync, openSync, writeSync, closeSync } from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
import { Emu, sleep } from './emu.mjs';
import { readRdb } from './rdbcheck.mjs';
import { recordFailure } from './faillog.mjs';

const ROOT = path.resolve(path.dirname(new URL(import.meta.url).pathname), '../..');
const ROMS = process.env.KICKSTART_DIR || `${process.env.HOME}/Documents/FS-UAE/Kickstarts`;
const ELF = `${ROOT}/out/HDPart.elf`;
const A500P = ['cpu_model=68000', 'chipset=ecs', 'chipset_compatible=A500+', 'chipmem_size=4'];
const A1200 = ['cpu_model=68020', 'chipset=aga', 'chipset_compatible=A1200', 'chipmem_size=4', 'fastmem_size=8'];
const KICKSTARTS = {
  ks204: { label: 'KS 2.04', rom: process.env.KS204_ROM || `${ROMS}/amiga-os-204.rom`, machine: A500P },
  ks31: { label: 'KS 3.1', rom: process.env.KS31_ROM || `${ROMS}/amiga-os-310-a1200.rom`, machine: A1200 },
  ks32: { label: 'KS 3.2', rom: process.env.KS32_ROM || `${ROMS}/kicka1200.rom`, machine: A1200 },
};
const MiB = 1 << 20;

function eq(a, b, what) { if (a !== b) throw new Error(`${what}: expected ${JSON.stringify(b)}, got ${JSON.stringify(a)}`); }
function ok(c, what) { if (!c) throw new Error(what); }
function has(text, s, what) { ok(text.includes(s), `${what}: no "${s}" in:\n${text}`); }

// A card with rdbtool's table. parts: [{ dev, bootable, pri, vol, files: { amigaName: hostPath } }].
// A part with `vol` is formatted with xdftool and gets the files; the others stay blank.
function makeCard(card, bytes, parts) {
  rmSync(card, { force: true });
  const pct = Math.floor(100 / parts.length);
  const add = parts.flatMap((p) => ['+', 'add', `size=${pct}%`, `name=${p.dev}`, 'dostype=ffs+intl', ...(p.bootable ? ['bootable=1', `pri=${p.pri ?? 0}`] : [])]);
  execFileSync('rdbtool', [card, 'create', `size=${bytes}`, '+', 'init', ...add], { stdio: 'pipe' });
  const r = readRdb(card), fd = openSync(card, 'r+');
  parts.forEach((p, i) => {
    if (!p.vol) return;
    const t = r.parts[i], tmp = `${card}.vol.hdf`;
    rmSync(tmp, { force: true });
    const cmds = ['+', 'makedir', 's'];
    for (const [to, from] of Object.entries(p.files || {})) cmds.push('+', 'write', from, to);
    execFileSync('xdftool', [tmp, 'create', `chs=${t.high - t.low + 1},1,${r.cylBlocks}`, '+', 'format', p.vol, 'ffs+intl', ...cmds], { stdio: 'pipe' });
    const d = readFileSync(tmp);
    writeSync(fd, d, 0, d.length, t.low * r.cylBlocks * 512);
    rmSync(tmp, { force: true });
  });
  closeSync(fd);
}

// The PART blocks that differ between two images, and the byte offsets within them.
function partDiff(before, after, rdb) {
  const a = readFileSync(before), b = readFileSync(after), out = {};
  const parts = new Map(rdb.parts.map((p) => [p.block, p]));
  for (let blk = 0; blk * 512 < a.length; blk++) {
    const x = a.subarray(blk * 512, blk * 512 + 512), y = b.subarray(blk * 512, blk * 512 + 512);
    if (x.equals(y)) continue;
    const p = parts.get(blk);
    if (!p) throw new Error(`block ${blk} changed, and it isn't a PART block`);
    const offs = [];
    for (let i = 0; i < 512; i++) if (x[i] !== y[i]) offs.push(i);
    out[blk] = offs;
  }
  return out;
}
// Offsets inside a PART block: the checksum, the name, pb_Flags and the DosEnvec fields by index.
const OFF = { CHK: [8, 12], FLAGS: [20, 24], NAME: [36, 68], env: (i) => [128 + i * 4, 132 + i * 4] };
const ENV = { BUFFERS: 11, MAXT: 13, MASK: 14, BOOTPRI: 15, DOSTYPE: 16 };
function onlyIn(offs, ranges, what) {
  for (const o of offs) ok(ranges.some(([lo, hi]) => o >= lo && o < hi), `${what}: byte ${o} of the PART block changed`);
}

class CliSuite {
  constructor(key, ks, scenario) {
    this.key = key; this.ks = ks; this.scenario = scenario;
    this.dir = `${ROOT}/out/target-cli/${key}/${scenario}`;
    this.results = [];
  }

  prepare({ boot, startup, cardParts, bootFromCard }) {
    rmSync(this.dir, { recursive: true, force: true });
    for (const d of ['boot/s', 'log', 'shots']) mkdirSync(`${this.dir}/${d}`, { recursive: true });
    copyFileSync(`${ROOT}/out/HDPart.exe`, `${this.dir}/boot/HDPart`);
    writeFileSync(`${this.dir}/boot/s/startup-sequence`, startup);
    this.card = `${this.dir}/card.hdf`;
    makeCard(this.card, 24 * MiB, cardParts(this.dir));
    copyFileSync(this.card, `${this.dir}/card-before.hdf`);
    this.cfg = `${this.dir}/test.uae`;
    writeFileSync(this.cfg, [
      'use_gui=no', `kickstart_rom_file=${this.ks.rom}`, ...this.ks.machine, 'nr_floppies=1', 'sound_output=none',
      ...(bootFromCard ? [] : [`filesystem2=ro,TESTBOOT:TESTBOOT:${this.dir}/boot,0`]),
      `filesystem2=rw,LOG:LOG:${this.dir}/log,-128`,
      `hardfile2=rw,:${this.card},0,0,0,512,${bootFromCard ? 0 : -128},,uae`, '',
    ].join('\n'));
    this.e = new Emu(this.cfg, ELF, `${this.dir}/emulator.log`);
    void boot;
  }

  log(name) { const f = `${this.dir}/log/${name}`; return existsSync(f) ? readFileSync(f, 'latin1') : ''; }
  rc() {
    const out = {};
    for (const l of this.log('rc.txt').split('\n')) { const m = l.trim().match(/^(\S+) (-?\d+)$/); if (m) out[m[1]] = Number(m[2]); }
    return out;
  }

  async step(name, fn) {
    const t = Date.now();
    try {
      await fn();
      this.results.push({ name, pass: true });
      console.log(`  ok   ${name} (${((Date.now() - t) / 1000).toFixed(1)}s)`);
    } catch (err) {
      this.results.push({ name, pass: false, err: err.message });
      console.log(`  FAIL ${name}: ${err.message}`);
      const shot = `${this.dir}/shots/FAIL-${this.results.length}.png`;
      try { await this.e.shot(shot); } catch { /* emulator gone */ }
      recordFailure(ROOT, { ks: this.key, name: `cli ${this.scenario}: ${name}`, error: err.message, lines: [], shot });
      throw err;
    }
  }

  async waitDone(timeout = 240000) {
    const end = Date.now() + timeout;
    while (Date.now() < end) {
      if (existsSync(`${this.dir}/log/done`)) return;
      await sleep(1000);
    }
    throw new Error(`the startup-sequence did not finish in ${timeout / 1000}s`);
  }
}

// One "name rc" line per command, so a script failing halfway shows where.
const run = (name, line) => `HDPart >LOG:${name}.txt ${line}\nEcho >>LOG:rc.txt ${name} $RC\n`;

async function commands(key, ks) {
  const s = new CliSuite(key, ks, 'commands');
  s.prepare({
    startup: ['FailAt 21\n',
      run('list', 'LIST'),
      run('show', 'SHOW dh1:'),
      run('set1', 'SET DH1 BOOTPRI=3 BUFFERS=50 MAXTRANSFER=SCSI MASK=0x7FFFFFFC'),
      run('set2', 'SET DH1 BOOTPRI=3 BUFFERS=50 MAXTRANSFER=SCSI MASK=0x7FFFFFFC'),
      run('notfound', 'SET DH9 BOOTPRI=1'),
      run('dupname', 'SET DH2 NAME=dh1'),
      run('nohandler', 'SET DH2 FS=PFS3'),
      run('mountedfs', 'SET DH2 FS=OFS'),
      run('badpri', 'SET DH2 BOOTPRI=200'),
      run('nothing', 'SET DH2'),
      run('rename', 'SET DH2 NAME=Work FS=OFS FORCE'),
      run('bp1', 'BOOTPRI DH0=2 Work=-1'),
      run('bp2', 'BOOTPRI DH0=2 Work=-1'),
      run('bpbad', 'BOOTPRI DH0'),
      run('bptest', 'BOOTPRI DH0=5 TEST'),
      run('quiet', 'SET DH1 BOOTPRI=3 QUIET'),
      run('quietbad', 'SET DH9 BOOTPRI=1 QUIET'),
      run('template', 'SET ?'),
      run('bogus', 'FROB'),
      run('list2', 'LIST'),
      'Echo >LOG:done done\n'].join(''),
    cardParts: () => [{ dev: 'DH0' }, { dev: 'DH1' }, { dev: 'DH2' }],
  });
  try {
    await s.step('Boot and run the script', async () => { await s.e.start(); await s.waitDone(); });
    await sleep(2000);
  } finally { await s.e.stop(); }

  const rc = s.rc();
  await s.step('Return codes', () => {
    const want = { list: 0, show: 0, set1: 5, set2: 0, notfound: 10, dupname: 10, nohandler: 10, mountedfs: 10, badpri: 10,
      nothing: 10, rename: 5, bp1: 5, bp2: 0, bpbad: 10, bptest: 5, quiet: 0, quietbad: 10, template: 0, bogus: 10, list2: 0 };
    for (const [k, v] of Object.entries(want)) eq(rc[k], v, `${k} return code`);
  });
  await s.step('LIST and SHOW', () => {
    const l = s.log('list.txt');
    has(l, 'uaehf.device unit 0', 'LIST'); has(l, 'DH0', 'LIST'); has(l, 'DH1', 'LIST'); has(l, 'FFS Intl', 'LIST');
    const sh = s.log('show.txt');
    has(sh, 'Name         DH1', 'SHOW'); has(sh, 'Boot pri     0', 'SHOW'); has(sh, 'Filesystem   FFS Intl (DOS\\3)', 'SHOW');
    has(sh, 'Mounted      DH1:', 'SHOW');
    has(s.log('list2.txt'), 'Work', 'LIST after the rename');
  });
  await s.step('What each command said', () => {
    has(s.log('set1.txt'), 'boot priority 0 -> 3', 'SET');
    has(s.log('set1.txt'), 'buffers 30 -> 50', 'SET');
    has(s.log('set2.txt'), 'already set, nothing written', 'SET again');
    has(s.log('notfound.txt'), 'no partition named DH9', 'not found');
    has(s.log('dupname.txt'), 'another partition on this disk', 'duplicate name');
    has(s.log('nohandler.txt'), "no PFS\\3 handler", 'no handler');
    has(s.log('mountedfs.txt'), 'is mounted', 'mounted FS change');
    has(s.log('bp1.txt'), 'DH0: boot priority 0 -> 2', 'BOOTPRI');
    has(s.log('bp1.txt'), "isn't bootable", 'BOOTPRI note');
    has(s.log('bp2.txt'), 'boot priority already 2', 'BOOTPRI again');
    has(s.log('bptest.txt'), 'would change boot priority 2 -> 5', 'TEST');
    has(s.log('bptest.txt'), 'TEST: nothing was written', 'TEST');
    eq(s.log('quiet.txt'), '', 'QUIET with nothing wrong');
    has(s.log('quietbad.txt'), 'no partition named DH9', 'QUIET still reports errors');
    has(s.log('template.txt'), 'PART/A', 'template');
    has(s.log('bogus.txt'), 'HDPart LIST', 'usage');
  });
  await s.step('Only the intended bytes of the PART blocks changed', () => {
    const before = readRdb(`${s.dir}/card-before.hdf`), after = readRdb(s.card);
    const diff = partDiff(`${s.dir}/card-before.hdf`, s.card, before);
    const [p0, p1, p2] = before.parts;
    onlyIn(diff[p0.block] || [], [OFF.CHK, OFF.env(ENV.BOOTPRI)], 'DH0');
    onlyIn(diff[p1.block] || [], [OFF.CHK, OFF.env(ENV.BUFFERS), OFF.env(ENV.MAXT), OFF.env(ENV.MASK), OFF.env(ENV.BOOTPRI)], 'DH1');
    onlyIn(diff[p2.block] || [], [OFF.CHK, OFF.NAME, OFF.env(ENV.DOSTYPE), OFF.env(ENV.BOOTPRI)], 'DH2');
    const [a0, a1, a2] = after.parts;
    eq(a0.bootPri, 2, 'DH0 boot priority');
    eq(a1.bootPri, 3, 'DH1 boot priority'); eq(a1.numBuffers, 50, 'DH1 buffers');
    eq(a1.maxTransfer, 0x00FFFFFF, 'DH1 MaxTransfer'); eq(a1.mask, 0x7FFFFFFC, 'DH1 Mask');
    eq(a2.name, 'Work', 'DH2 renamed'); eq(a2.dosType, 0x444F5300, 'Work filesystem'); eq(a2.bootPri, -1, 'Work boot priority');
    eq(after.parts.length, 3, 'partition count');
  });
  return s.results;
}

async function reboot(key, ks) {
  const s = new CliSuite(key, ks, 'reboot');
  s.prepare({
    bootFromCard: true,
    startup: 'FailAt 21\nHDPart >>LOG:boot.txt BOOTPRI DH0=2 DH1=0 REBOOT\nEcho >>LOG:boot.txt rc $RC\nEcho >LOG:done done\n',
    cardParts: (dir) => [
      { dev: 'DH0', bootable: true, pri: 10, vol: 'CardBoot', files: { HDPart: `${ROOT}/out/HDPart.exe`, 's/startup-sequence': `${dir}/boot/s/startup-sequence` } },
      { dev: 'DH1', vol: 'Work' },
    ],
  });
  try {
    await s.step('Boot from the card: one reboot, then nothing to change', async () => {
      await s.e.start();
      await s.waitDone(300000);
      const first = s.log('boot.txt');
      await sleep(20000);                      // a loop would boot again and add to the log
      const log = s.log('boot.txt');
      eq(log, first, 'the log after another 20 seconds (a reboot loop?)');
      eq((log.match(/boot priority 10 -> 2/g) || []).length, 1, 'changes written');
      eq((log.match(/Rebooting/g) || []).length, 1, 'reboots');
      eq((log.match(/boot priority already 2/g) || []).length, 1, 'second boot finds nothing to change');
      has(log, 'rc 0', 'second boot return code');
    });
  } finally { await s.e.stop(); }
  await s.step('Only DH0 boot priority changed on the card', () => {
    const before = readRdb(`${s.dir}/card-before.hdf`), after = readRdb(s.card);
    const diff = partDiff(`${s.dir}/card-before.hdf`, s.card, before);
    onlyIn(diff[before.parts[0].block] || [], [OFF.CHK, OFF.env(ENV.BOOTPRI)], 'DH0');
    eq(diff[before.parts[1].block], undefined, 'DH1 block');
    eq(after.parts[0].bootPri, 2, 'DH0 boot priority');
  });
  return s.results;
}

const keys = process.argv.slice(2).filter((k) => KICKSTARTS[k]);
const summary = [];
let failed = 0;
for (const key of keys.length ? keys : Object.keys(KICKSTARTS)) {
  const ks = KICKSTARTS[key];
  if (!existsSync(ks.rom)) { console.log(`${ks.label}: no ROM at ${ks.rom}, skipped`); continue; }
  for (const [name, fn] of [['commands', commands], ['reboot', reboot]]) {
    console.log(`${ks.label}: ${name}`);
    let res = [];
    try { res = await fn(key, ks); } catch (err) { res = [{ name, pass: false, err: err.message }]; }
    const bad = res.filter((r) => !r.pass).length;
    failed += bad;
    summary.push(`${ks.label.padEnd(8)} ${name.padEnd(9)} ${bad ? 'FAILED' : 'passed'}`);
  }
}
console.log(`\n=== Summary ===\n${summary.join('\n')}`);
process.exit(failed ? 1 : 0);
