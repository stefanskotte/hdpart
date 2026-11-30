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
import { copyFileSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync, openSync, writeSync, closeSync, readSync } from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
import { Emu, sleep } from './emu.mjs';
import { readRdb, partInfo } from './rdbcheck.mjs';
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
const HANDLER = process.env.HDPART_TEST_FS || `${ROOT}/amiga_hd/pfs3aio`;

function eq(a, b, what) { if (a !== b) throw new Error(`${what}: expected ${JSON.stringify(b)}, got ${JSON.stringify(a)}`); }
function ok(c, what) { if (!c) throw new Error(what); }
function has(text, s, what) { ok(text.includes(s), `${what}: no "${s}" in:\n${text}`); }

// A card with rdbtool's table. parts: [{ dev, bootable, pri, vol, files: { amigaName: hostPath } }].
// A part with `vol` is formatted with xdftool and gets the files; the others stay blank.
function makeCard(card, bytes, parts) {
  rmSync(card, { force: true });
  if (!parts.length) { const fd = openSync(card, 'w'); if (bytes) writeSync(fd, Buffer.alloc(1), 0, 1, bytes - 1); closeSync(fd); return; }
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
    execFileSync('xdftool', [tmp, 'create', `chs=${t.high - t.low + 1},1,${r.cylBlocks}`, '+', 'format', p.vol, p.fmt || 'ffs+intl', ...cmds], { stdio: 'pipe' });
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

  prepare({ startup, cardParts, bootFromCard, cardBytes = 24 * MiB, controller = 'uae', machine, card2Parts, card2Bytes = 8 * MiB }) {
    rmSync(this.dir, { recursive: true, force: true });
    for (const d of ['boot/s', 'log', 'shots']) mkdirSync(`${this.dir}/${d}`, { recursive: true });
    copyFileSync(`${ROOT}/out/HDPart.exe`, `${this.dir}/boot/HDPart`);
    if (existsSync(HANDLER)) copyFileSync(HANDLER, `${this.dir}/boot/pfs3aio`);
    writeFileSync(`${this.dir}/boot/s/startup-sequence`, startup);
    this.card = `${this.dir}/card.hdf`;
    makeCard(this.card, cardBytes, cardParts(this.dir));
    copyFileSync(this.card, `${this.dir}/card-before.hdf`);
    this.card2 = card2Parts ? `${this.dir}/card2.hdf` : null;
    if (card2Parts) makeCard(this.card2, card2Bytes, card2Parts(this.dir));
    this.cfg = `${this.dir}/test.uae`;
    writeFileSync(this.cfg, [
      'use_gui=no', `kickstart_rom_file=${this.ks.rom}`, ...(machine || this.ks.machine), 'nr_floppies=1', 'sound_output=none',
      ...(bootFromCard ? [] : [`filesystem2=ro,TESTBOOT:TESTBOOT:${this.dir}/boot,0`]),
      `filesystem2=rw,LOG:LOG:${this.dir}/log,-128`,
      `hardfile2=rw,:${this.card},0,0,0,512,${bootFromCard ? 0 : -128},,${controller}`,
      ...(this.card2 ? [`hardfile2=rw,:${this.card2},0,0,0,512,-128,,${controller}`] : []), '',
    ].join('\n'));
    this.e = new Emu(this.cfg, ELF, `${this.dir}/emulator.log`);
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
      try {                                     // where the guest is stuck
        const tasks = JSON.parse(await this.e.tool('winuae_tasks'));
        writeFileSync(`${this.dir}/shots/FAIL-${this.results.length}-tasks.json`, JSON.stringify(tasks, null, 1));
      } catch { /* emulator gone */ }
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
      run('show0', 'SHOW DH0'),
      run('show2', 'SHOW DH2'),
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
      run('bpat', 'BOOTPRI DH0@1.3 Work@99 TEST'),
      run('bpatnone', 'BOOTPRI DH0@99 Work@98 TEST'),
      run('bpatmix', 'BOOTPRI DH0@40 Work=1'),
      run('quiet', 'SET DH1 BOOTPRI=3 QUIET'),
      run('quietbad', 'SET DH9 BOOTPRI=1 QUIET'),
      run('template', 'SET ?'),
      run('bogus', 'FROB'),
      run('list2', 'LIST'),
      'Echo >LOG:done done\n'].join(''),
    // DH1 formatted as its table says; DH2 formatted as plain FFS while its table says FFS Intl
    cardParts: () => [{ dev: 'DH0' }, { dev: 'DH1', vol: 'One' }, { dev: 'DH2', vol: 'Two', fmt: 'ffs' }],
  });
  try {
    await s.step('Boot and run the script', async () => { await s.e.start(); await s.waitDone(); });
    await sleep(2000);
  } finally { await s.e.stop(); }

  const rc = s.rc();
  await s.step('Return codes', () => {
    const want = { list: 0, show: 0, show0: 0, show2: 0, set1: 5, set2: 0, notfound: 10, dupname: 10, nohandler: 10, mountedfs: 10, badpri: 10,
      nothing: 10, rename: 5, bp1: 5, bp2: 0, bpbad: 10, bptest: 5, bpat: 5, bpatnone: 10, bpatmix: 10, quiet: 0, quietbad: 10, template: 0, bogus: 10, list2: 0 };
    for (const [k, v] of Object.entries(want)) eq(rc[k], v, `${k} return code`);
  });
  await s.step('LIST and SHOW', () => {
    const l = s.log('list.txt');
    has(l, 'uaehf.device unit 0', 'LIST'); has(l, 'DH0', 'LIST'); has(l, 'DH1', 'LIST'); has(l, 'FFS Intl', 'LIST');
    const sh = s.log('show.txt');
    has(sh, 'Name         DH1', 'SHOW'); has(sh, 'Boot pri     0', 'SHOW'); has(sh, 'Filesystem   FFS Intl (DOS\\3)', 'SHOW');
    has(sh, 'Mounted      DH1:', 'SHOW');
    has(sh, 'Formatted    DOS\\3 (FFS Intl)', 'SHOW formatted type');
    ok(!sh.includes('isn\'t what the table says'), 'SHOW: no mismatch on DH1');
    has(s.log('show0.txt'), 'Formatted    not formatted', 'SHOW on an unformatted partition');
    has(s.log('show2.txt'), 'Formatted    DOS\\1 (FFS)', 'SHOW on DH2');
    has(s.log('show2.txt'), "isn't what the table says", 'SHOW flags the mismatch');
    has(l, '! formatted as DOS\\1 (FFS), but the table says DOS\\3', 'LIST flags the mismatch');
    eq((l.match(/! formatted as/g) || []).length, 1, 'LIST flags only DH2');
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
    has(s.log('bpat.txt'), 'is running: DH0 should boot', 'NAME@KICKSTART');
    has(s.log('bpat.txt'), 'would change boot priority -1 -> 0', 'NAME@KICKSTART lowers the others');
    has(s.log('bpatnone.txt'), 'every partition named is for a newer one', 'NAME@KICKSTART with none older');
    has(s.log('bpatmix.txt'), 'not both', 'mixed forms');
    eq(s.log('quiet.txt'), '', 'QUIET with nothing wrong');
    has(s.log('quietbad.txt'), 'no partition named DH9', 'QUIET still reports errors');
    has(s.log('template.txt'), 'PART/A', 'template');
    has(s.log('bogus.txt'), 'LIST [DRIVER=]', 'usage');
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
    startup: 'FailAt 21\nHDPart >>LOG:boot.txt DELETE DH1 FORCE\nEcho >>LOG:boot.txt del $RC\n' +
      'HDPart >>LOG:boot.txt BACKUP DH0 TO=LOG:sys.hdpb\nEcho >>LOG:boot.txt sys $RC\n' +
      'HDPart >>LOG:boot.txt BOOTPRI DH0=2 DH1=0 REBOOT\nEcho >>LOG:boot.txt rc $RC\nEcho >LOG:done done\n',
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
      eq((log.match(/HDPart: you booted from/g) || []).length, 2, 'layout change refused on the boot disk, both boots');
      eq((log.match(/^del 10$/gm) || []).length, 2, 'DELETE return code on the boot disk');
      eq((log.match(/^sys 10$/gm) || []).length, 2, 'BACKUP of the SYS: partition refused');
      eq((log.match(/partition you booted from/g) || []).length, 2, 'BACKUP of SYS: says why');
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

// Mark partitions "don't mount" (pb_Flags bit 1) on the host, so they stay unmounted at boot.
function noMount(card, indexes) {
  const r = readRdb(card), fd = openSync(card, 'r+');
  for (const i of indexes) {
    const blk = r.parts[i].block, b = Buffer.alloc(512);
    readSync(fd, b, 0, 512, blk * 512);
    b.writeUInt32BE((b.readUInt32BE(20) | 2) >>> 0, 20);
    const n = b.readUInt32BE(4);
    b.writeUInt32BE(0, 8);
    let sum = 0;
    for (let k = 0; k < n; k++) sum = (sum + b.readUInt32BE(k * 4)) >>> 0;
    b.writeUInt32BE((0x100000000 - sum) >>> 0, 8);
    writeSync(fd, b, 0, 512, blk * 512);
  }
  closeSync(fd);
}

// A partition backup header (src/backup.c's layout), for files the guest can't make itself.
function backupHeader({ first, count, dosType, env, sum = 0, name = 'X' }) {
  const b = Buffer.alloc(512);
  b.write('HDPB', 0, 'latin1'); b.writeUInt32BE(1, 4); b.writeUInt32BE(2, 8);
  b.writeUInt32BE(512, 28); b.writeUInt32BE(first, 40); b.writeUInt32BE(count, 44); b.writeUInt32BE(sum, 48);
  env.forEach((v, i) => b.writeUInt32BE((i === 16 ? dosType : v) >>> 0, 64 + i * 4));
  b.write(name, 64 + 20 * 4 + 40, 'latin1');
  let s = 0;
  for (let k = 0; k < 128; k++) s = (s + b.readUInt32BE(k * 4)) >>> 0;
  b.writeUInt32BE((0x100000000 - s) >>> 0, 12);
  return b;
}

// Table and partition backups, VERIFY, RESTORE and MOUNTLIST. Card 1 (unit 2): DH0 mounted
// with files, DH1 and DH2 not mounted. Card 2 (unit 3): smaller, nothing mounted.
async function backup(key, ks) {
  const s = new CliSuite(key, ks, 'backup');
  const C1 = 'DRIVER=uaehf.device UNIT=2', C2 = 'DRIVER=uaehf.device UNIT=3';
  // Files for DH0, made before the card: a backup header claiming DH0 itself (a restore
  // from it must be refused before it reads its data), and a file a refused backup keeps.
  const pre = `${ROOT}/out/target-cli/${key}/backup-files`;
  mkdirSync(pre, { recursive: true });
  makeCard(`${pre}/probe.hdf`, 24 * MiB, [{ dev: 'DH0' }, { dev: 'DH1' }, { dev: 'DH2' }]);
  {
    const pr = readRdb(`${pre}/probe.hdf`), d0 = pr.parts[0];
    const pb0 = readFileSync(`${pre}/probe.hdf`).subarray(d0.block * 512, d0.block * 512 + 512);
    const env0 = Array.from({ length: 17 }, (_, i) => pb0.readUInt32BE(128 + i * 4));
    writeFileSync(`${pre}/self.hdpb`, backupHeader({ first: d0.low * pr.cylBlocks, count: (d0.high - d0.low + 1) * pr.cylBlocks, dosType: d0.dosType, env: env0 }));
    writeFileSync(`${pre}/keep.hdpb`, 'keep me\n');
    rmSync(`${pre}/probe.hdf`);
  }
  s.prepare({
    startup: ['FailAt 21\n',
      run('tb', `BACKUP ${C2} TO=LOG:table.hdpb`),
      run('tset', `SET T1 BOOTPRI=3 ${C2}`),
      run('tv1', `VERIFY ${C2} FROM=LOG:table.hdpb`),
      run('trnf', `RESTORE ${C2} FROM=LOG:table.hdpb`),
      run('trtest', `RESTORE ${C2} FROM=LOG:table.hdpb TEST`),
      run('tr', `RESTORE ${C2} FROM=LOG:table.hdpb FORCE`),
      run('tv2', `VERIFY ${C2} FROM=LOG:table.hdpb`),
      run('trmnt', `RESTORE ${C1} FROM=LOG:table.hdpb FORCE`),
      run('trkind', 'RESTORE DH1 FROM=LOG:table.hdpb FORCE'),
      run('pb', 'BACKUP DH0 TO=LOG:dh0.hdpb'),
      run('pv', 'VERIFY DH0 FROM=LOG:dh0.hdpb'),
      'CD DH0:\nEcho >>LOG:rc.txt cd0 $RC\nCD LOG:\n',
      run('pbself', 'BACKUP DH0 TO=DH0:keep.hdpb'),
      'If EXISTS DH0:keep.hdpb\nEcho >>LOG:rc.txt kept 1\nEndIf\n',
      run('prself', 'RESTORE DH0 FROM=DH0:self.hdpb FORCE'),
      run('prnf', 'RESTORE DH1 FROM=LOG:dh0.hdpb'),
      run('pr', 'RESTORE DH1 FROM=LOG:dh0.hdpb FORCE'),
      // DH1 is marked "don't mount": the restore leaves it unmounted
      run('pshow', 'SHOW DH1'),
      run('pv1', 'VERIFY DH1 FROM=LOG:dh0.hdpb'),
      run('psmall', 'RESTORE T0 FROM=LOG:dh0.hdpb FORCE'),
      run('psfs', 'RESTORE DH2 FROM=LOG:sfs.hdpb FORCE'),
      run('pshort', 'RESTORE DH2 FROM=LOG:short.hdpb FORCE'),
      run('ml', `MOUNTLIST ${C1} TO=LOG:MountList`),
      run('ml1', 'MOUNTLIST DH2 TO=LOG:MountList1'),
      'Echo >LOG:done done\n'].join(''),
    cardParts: () => [{ dev: 'DH0', vol: 'One', files: { HDPart: `${ROOT}/out/HDPart.exe`, 'self.hdpb': `${pre}/self.hdpb`, 'keep.hdpb': `${pre}/keep.hdpb` } }, { dev: 'DH1' }, { dev: 'DH2', vol: 'Two' }],
    card2Parts: () => [{ dev: 'T0' }, { dev: 'T1' }],
  });
  noMount(s.card, [1, 2]); copyFileSync(s.card, `${s.dir}/card-before.hdf`);
  noMount(s.card2, [0, 1]); copyFileSync(s.card2, `${s.dir}/card2-before.hdf`);
  const r1 = readRdb(s.card), dh2 = r1.parts[2], cyl = r1.cylBlocks;
  const dh2first = dh2.low * cyl, dh2count = (dh2.high - dh2.low + 1) * cyl;
  const pb = readFileSync(s.card).subarray(dh2.block * 512, dh2.block * 512 + 512);
  const env = Array.from({ length: 17 }, (_, i) => pb.readUInt32BE(128 + i * 4));
  // an SFS backup made somewhere else on a disk (only its header is read before the refusal)
  writeFileSync(`${s.dir}/log/sfs.hdpb`, backupHeader({ first: dh2first + cyl, count: dh2count, dosType: 0x53465300, env }));
  // a backup cut short: its header promises DH2's size, the data isn't there
  writeFileSync(`${s.dir}/log/short.hdpb`, Buffer.concat([backupHeader({ first: dh2first, count: dh2count, dosType: 0x444F5303, env }), Buffer.alloc(512 * 10)]));
  try {
    await s.step('Boot and run the script', async () => { await s.e.start(); await s.waitDone(1200000); });  // 8 MB copies on a 68000
    await sleep(3000);
  } finally { await s.e.stop(); }
  const rc = s.rc();
  await s.step('Return codes', () => {
    const want = { tb: 0, tset: 5, tv1: 5, trnf: 10, trtest: 5, tr: 5, tv2: 0, trmnt: 10, trkind: 10, pb: 0, cd0: 0, pbself: 10, kept: 1, prself: 10, pv: 0,
      prnf: 10, pr: 5, pshow: 0, pv1: 0, psmall: 10, psfs: 10, pshort: 10, ml: 0, ml1: 0 };
    for (const [k, v] of Object.entries(want)) eq(rc[k], v, `${k} return code`);
  });
  await s.step('What the commands said', () => {
    has(s.log('tv1.txt'), 'differs from the backup', 'VERIFY after SET');
    has(s.log('tv1.txt'), 'PART T1', 'VERIFY names the block');
    has(s.log('trnf.txt'), 'add FORCE', 'RESTORE without FORCE');
    has(s.log('trtest.txt'), 'TEST: nothing was written', 'RESTORE TEST');
    has(s.log('tv2.txt'), 'matches', 'VERIFY after RESTORE');
    has(s.log('trmnt.txt'), 'is mounted as', 'table RESTORE with a mounted partition');
    has(s.log('trkind.txt'), 'table backup', 'table backup onto a partition');
    has(s.log('pbself.txt'), 'on the partition itself', 'backup file on the partition');
    has(s.log('prself.txt'), 'on the partition itself', 'restore from a file on the partition');
    has(s.log('psmall.txt'), 'needs exactly', 'restore onto a smaller partition');
    has(s.log('psfs.txt'), 'SFS', 'SFS backup elsewhere');
    has(s.log('pshort.txt'), 'shorter than its header', 'truncated backup');
    ok(!s.log('pshow.txt').includes('Mounted      DH1:'), 'DH1, marked "don\'t mount", stays unmounted after RESTORE');
    ok(!/Backing up DH\d \S/.test(s.log('pbself.txt')), 'a refusal starts on its own line');
  });
  await s.step('Card 2: the table restored byte for byte', () => {
    const before = readFileSync(`${s.dir}/card2-before.hdf`), after = readFileSync(s.card2), file = readFileSync(`${s.dir}/log/table.hdpb`);
    const n = file.readUInt32BE(44);
    ok(n > 0 && file.length === 512 + n * 512, 'table backup size');
    ok(file.subarray(512).equals(before.subarray(0, n * 512)), 'the backup holds the table as it was');
    ok(after.subarray(0, n * 512).equals(before.subarray(0, n * 512)), 'the table after RESTORE is the one before SET');
    eq(readRdb(s.card2).parts[1].bootPri, 0, 'T1 boot priority after RESTORE');
  });
  await s.step('Card 1: DH0 backed up, DH1 restored from it, DH2 untouched', () => {
    const r = readRdb(s.card), file = readFileSync(`${s.dir}/log/dh0.hdpb`), card = readFileSync(s.card), before = readFileSync(`${s.dir}/card-before.hdf`);
    const span = (p) => [p.low * r.cylBlocks * 512, (p.high + 1) * r.cylBlocks * 512];
    const [a0, b0] = span(r.parts[0]), [a1, b1] = span(r.parts[1]), [a2, b2] = span(r.parts[2]);
    eq(file.length, 512 + (b0 - a0), 'partition backup size');
    ok(file.subarray(512).equals(card.subarray(a1, b1)), 'DH1 holds the backup');
    ok(partInfo(s.card, r, r.parts[1]).hasLabel('One'), 'DH1 label');
    ok(card.subarray(a2, b2).equals(before.subarray(a2, b2)), 'DH2 unchanged by the refused restores');
    ok(!readdirSync(`${s.dir}/log`).some((f) => f.endsWith('.tmp')), 'no temporary file left behind');
  });
  await s.step('MountList text', () => {
    const t = s.log('MountList'), t1 = s.log('MountList1');
    for (const n of ['DH0:', 'DH1:', 'DH2:']) has(t, `\n${n}\n`, 'entry');
    has(t, 'Device = uaehf.device', 'Device'); has(t, 'Unit = 2', 'Unit');
    has(t, 'DosType = 0x444F5303', 'DosType'); has(t, 'FileSystem = L:FastFileSystem', 'FileSystem');
    eq((t.match(/Mount = 1/g) || []).length, 1, 'Mount = 1 only for the partition that mounts at boot');
    has(t1, '\nDH2:\n', 'one partition'); ok(!t1.includes('DH0:'), 'only DH2');
  });
  return s.results;
}

// Every layout command on a blank card, formatting included, then the refusals once
// partitions are mounted.
async function layout(key, ks) {
  const s = new CliSuite(key, ks, 'layout');
  const D = 'DRIVER=uaehf.device UNIT=2';
  s.prepare({
    startup: ['FailAt 21\n',
      run('initnf', `INIT ${D}`),
      run('splittest', `SPLIT ${D} COUNT=3 TEST`),
      run('split', `SPLIT ${D} COUNT=3 FORCE`),
      run('delete', 'DELETE DH2 FORCE'),
      run('resize', 'RESIZE DH1 SIZE=3 FORCE'),
      run('addbig', `ADD ${D} NAME=Games SIZE=500 FORCE`),
      run('add', `ADD ${D} NAME=Games SIZE=4 BOOTPRI=-5 MAXTRANSFER=SCSI FORCE`),
      run('add2', `ADD ${D} FORCE`),
      run('fsadd', `FILESYSTEM ADD ${D} FILE=SYS:pfs3aio FORCE`),
      run('fslist', `FILESYSTEM LIST ${D}`),
      run('setfs', 'SET Games FS=PFS3'),
      run('fsrmused', `FILESYSTEM REMOVE ${D} DOSTYPE=PFS3 FORCE`),
      run('fmtnf', 'FORMAT DH0'),
      run('fmt0', 'FORMAT DH0 NAME=Sys FORCE'),
      run('fmtg', 'FORMAT Games NAME=Play FORCE'),
      'Echo >DH0:hello hi\nEcho >>LOG:rc.txt echo $RC\n',
      run('initmnt', `INIT ${D} FORCE`),
      run('delmnt', 'DELETE DH0 FORCE'),
      run('resizemnt', 'RESIZE Games SIZE=2 FORCE'),
      run('loadbad', 'LOADDRIVER SYS:s/startup-sequence'),
      run('list', 'LIST'),
      'Echo >LOG:done done\n'].join(''),
    cardParts: () => [],
  });
  try {
    await s.step('Boot and run the script', async () => { await s.e.start(); await s.waitDone(400000); });
    await sleep(5000);                       // let the new volumes write out
  } finally { await s.e.stop(); }
  const rc = s.rc();
  await s.step('Return codes', () => {
    const want = { initnf: 10, splittest: 5, split: 5, delete: 5, resize: 5, addbig: 10, add: 5, add2: 5, fsadd: 5, fslist: 0,
      setfs: 5, fsrmused: 10, fmtnf: 10, fmt0: 5, fmtg: 5, echo: 0, initmnt: 10, delmnt: 10, resizemnt: 10, loadbad: 10, list: 0 };
    for (const [k, v] of Object.entries(want)) eq(rc[k], v, `${k} return code`);
  });
  await s.step('What the commands said', () => {
    has(s.log('initnf.txt'), 'add FORCE', 'INIT without FORCE');
    has(s.log('splittest.txt'), 'nothing was written', 'SPLIT TEST');
    has(s.log('addbig.txt'), "doesn't fit", 'ADD too big');
    has(s.log('fslist.txt'), 'PFS\\3', 'FILESYSTEM LIST');
    has(s.log('fsrmused.txt'), 'Games uses that filesystem', 'REMOVE in use');
    has(s.log('initmnt.txt'), 'is mounted as', 'INIT with mounted partitions');
    has(s.log('delmnt.txt'), 'is mounted as', 'DELETE mounted');
    has(s.log('resizemnt.txt'), 'is mounted as', 'RESIZE mounted');
    has(s.log('loadbad.txt'), 'driver', 'LOADDRIVER refused');
  });
  await s.step('The card: table, embedded handler and volumes', () => {
    const r = readRdb(s.card);
    eq(r.parts.map((p) => p.name).join(), 'DH0,DH1,Games,DH2', 'partitions');
    ok(r.parts[1].high - r.parts[1].low + 1 < r.parts[0].high - r.parts[0].low + 1, 'DH1 is smaller than DH0 after RESIZE');
    eq(r.parts[2].dosType, 0x50465303, 'Games filesystem'); eq(r.parts[2].bootPri, -5, 'Games boot priority');
    eq(r.parts[2].maxTransfer, 0x00FFFFFF, 'Games MaxTransfer');
    eq(r.parts[3].high, r.hiCyl, 'ADD with no SIZE fills the rest');
    eq(r.fs.length, 1, 'embedded filesystems'); eq(r.fs[0].dosType, 0x50465303, 'embedded DosType');
    ok(r.fs[0].seg.subarray(0, readFileSync(HANDLER).length).equals(readFileSync(HANDLER)), 'embedded handler byte-exact');
    const p0 = partInfo(s.card, r, r.parts[0]), pg = partInfo(s.card, r, r.parts[2]);
    eq((p0.magic >>> 8).toString(16), '444f53', 'DH0 DOS signature'); ok(p0.hasLabel('Sys'), 'DH0 label');
    eq((pg.magic >>> 8).toString(16), '504653', 'Games PFS signature'); ok(pg.hasLabel('Play'), 'Games label');
  });
  return s.results;
}

// QUICKSETUP on emulated IDE. An A500+ has no IDE port, so KS 2.04 must refuse.
async function quick(key, ks) {
  const s = new CliSuite(key, ks, 'quick');
  const ide = key !== 'ks204';
  s.prepare({
    startup: ['FailAt 21\n',
      run('qtest', 'QUICKSETUP WORK TEST'),
      run('qnf', 'QUICKSETUP WORK'),
      run('qrun', 'QUICKSETUP WORK GAMES FORCE'),
      run('list', 'LIST'),
      'Echo >LOG:done done\n'].join(''),
    cardParts: () => [], cardBytes: 256 * MiB, controller: ide ? 'ide0' : 'uae',
  });
  try {
    await s.step('Boot and run the script', async () => { await s.e.start(); await s.waitDone(600000); });
    await sleep(5000);
  } finally { await s.e.stop(); }
  const rc = s.rc();
  if (!ide) {
    await s.step('Refused on a machine without an IDE port', () => {
      eq(rc.qtest, 10, 'QUICKSETUP TEST'); eq(rc.qrun, 10, 'QUICKSETUP FORCE');
      has(s.log('qrun.txt'), 'Quick setup:', 'refusal text');
      eq(readFileSync(s.card).some((b) => b !== 0), false, 'card untouched');
    });
    return s.results;
  }
  await s.step('Return codes', () => { eq(rc.qtest, 5, 'TEST'); eq(rc.qnf, 10, 'without FORCE'); eq(rc.qrun, 5, 'run'); });
  await s.step('What it said', () => {
    has(s.log('qtest.txt'), 'It becomes:', 'TEST layout');
    has(s.log('qtest.txt'), 'nothing was written', 'TEST');
    has(s.log('qrun.txt'), 'The card is ready', 'run');
  });
  await s.step('The card: three partitions, formatted and labelled', () => {
    const r = readRdb(s.card);
    eq(r.parts.map((p) => p.name).join(), 'DH0,DH1,DH2', 'partitions');
    ['System', 'Work', 'Games'].forEach((v, i) => {
      const p = partInfo(s.card, r, r.parts[i]);
      eq((p.magic >>> 8).toString(16), '444f53', `${v} DOS signature`); ok(p.hasLabel(v), `${v} label`);
    });
  });
  return s.results;
}

const keys = process.argv.slice(2).filter((k) => KICKSTARTS[k]);
const summary = [];
let failed = 0;
for (const key of keys.length ? keys : Object.keys(KICKSTARTS)) {
  const ks = KICKSTARTS[key];
  if (!existsSync(ks.rom)) { console.log(`${ks.label}: no ROM at ${ks.rom}, skipped`); continue; }
  const only = (process.env.CLI_ONLY || '').split(',').filter(Boolean);
  for (const [name, fn] of [['commands', commands], ['reboot', reboot], ['layout', layout], ['quick', quick], ['backup', backup]]) {
    if (only.length && !only.includes(name)) continue;
    console.log(`${ks.label}: ${name}`);
    let res = [];
    try { res = await fn(key, ks); } catch (err) { res = [{ name, pass: false, err: err.message }]; console.log(`  ${name}: ${err.message}`); }
    const bad = res.filter((r) => !r.pass).length;
    failed += bad;
    summary.push(`${ks.label.padEnd(8)} ${name.padEnd(9)} ${bad ? 'FAILED' : 'passed'}`);
  }
}
console.log(`\n=== Summary ===\n${summary.join('\n')}`);
process.exit(failed ? 1 : 0);
