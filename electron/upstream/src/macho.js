'use strict';
// Minimal Mach-O reader: enough to tell whether a native addon can load on this
// system, and what would have to change for it to.
const fs = require('fs');

const MH_MAGIC_64 = 0xfeedfacf;
const FAT_MAGIC = 0xcafebabe;
const FAT_MAGIC_64 = 0xcafebabf;
const CPU_TYPE_X86_64 = 0x01000007;
const CPU_TYPE_ARM64 = 0x0100000c;

const LC_LOAD_DYLIB = 0x0c;
const LC_LOAD_WEAK_DYLIB = 0x80000018;
const LC_REEXPORT_DYLIB = 0x8000001f;
const LC_VERSION_MIN_MACOSX = 0x24;
const LC_BUILD_VERSION = 0x32;
const LC_DYLD_CHAINED_FIXUPS = 0x80000034;
const LC_DYLD_INFO_ONLY = 0x80000022;
const LC_SYMTAB = 0x02;
const LC_SEGMENT_64 = 0x19;
const N_TYPE = 0x0e;
const N_UNDF = 0x00;
const N_EXT = 0x01;

function formatVersion(value) {
  return `${(value >> 16) & 0xffff}.${(value >> 8) & 0xff}.${value & 0xff}`;
}

// Returns the slice offsets in a fat binary, or a single zero offset for a thin one.
function slices(buf) {
  const magic = buf.readUInt32BE(0);
  if (magic !== FAT_MAGIC && magic !== FAT_MAGIC_64) return [{ offset: 0, cpuType: null }];
  const count = buf.readUInt32BE(4);
  const wide = magic === FAT_MAGIC_64;
  const out = [];
  for (let i = 0; i < count; i++) {
    const base = 8 + i * (wide ? 32 : 20);
    out.push({
      cpuType: buf.readUInt32BE(base),
      offset: wide ? Number(buf.readBigUInt64BE(base + 8)) : buf.readUInt32BE(base + 8),
    });
  }
  return out;
}

function readSlice(buf, offset) {
  if (buf.readUInt32LE(offset) !== MH_MAGIC_64) return null;
  const ncmds = buf.readUInt32LE(offset + 16);
  const result = {
    sliceOffset: offset,
    cpuType: buf.readUInt32LE(offset + 4),
    dylibs: [],
    weakDylibs: [],
    dylibOrder: [],
    minos: null,
    platform: null,
    sdk: null,
    versionMin: null,
    chainedFixups: false,
    dyldInfo: false,
  };
  result.symtab = null;
  let cursor = offset + 32;
  for (let i = 0; i < ncmds; i++) {
    const cmd = buf.readUInt32LE(cursor);
    const cmdsize = buf.readUInt32LE(cursor + 4);
    if (cmdsize < 8) break;
    if (cmd === LC_LOAD_DYLIB || cmd === LC_LOAD_WEAK_DYLIB || cmd === LC_REEXPORT_DYLIB) {
      const nameOffset = buf.readUInt32LE(cursor + 8);
      const start = cursor + nameOffset;
      let end = start;
      while (end < cursor + cmdsize && buf[end] !== 0) end++;
      const name = buf.slice(start, end).toString('utf8');
      (cmd === LC_LOAD_WEAK_DYLIB ? result.weakDylibs : result.dylibs).push(name);
      result.dylibOrder.push(name);
    } else if (cmd === LC_BUILD_VERSION) {
      result.platform = buf.readUInt32LE(cursor + 8);
      result.minos = formatVersion(buf.readUInt32LE(cursor + 12));
      result.sdk = formatVersion(buf.readUInt32LE(cursor + 16));
    } else if (cmd === LC_VERSION_MIN_MACOSX) {
      result.versionMin = formatVersion(buf.readUInt32LE(cursor + 8));
    } else if (cmd === LC_DYLD_CHAINED_FIXUPS) {
      result.chainedFixups = true;
    } else if (cmd === LC_DYLD_INFO_ONLY) {
      result.dyldInfo = true;
    } else if (cmd === LC_SYMTAB) {
      result.symtab = {
        symoff: buf.readUInt32LE(cursor + 8),
        nsyms: buf.readUInt32LE(cursor + 12),
        stroff: buf.readUInt32LE(cursor + 16),
        strsize: buf.readUInt32LE(cursor + 20),
      };
    }
    cursor += cmdsize;
  }
  return result;
}

// Undefined symbols grouped by the dylib they bind to. In a two-level
// namespace the library ordinal in n_desc names that dylib exactly, so a stub
// can be generated with no guessing about which framework owns which symbol.
function undefinedSymbolsByLibrary(buf, slice) {
  const groups = new Map();
  if (!slice.symtab) return groups;
  // Ordinals are 1-based over LC_LOAD_DYLIB/WEAK/REEXPORT in load-command order.
  const ordered = slice.dylibOrder || [];
  const { symoff, nsyms, stroff } = slice.symtab;
  for (let i = 0; i < nsyms; i++) {
    const entry = slice.sliceOffset + symoff + i * 16;
    if (entry + 16 > buf.length) break;
    const strx = buf.readUInt32LE(entry);
    const type = buf.readUInt8(entry + 4);
    const desc = buf.readUInt16LE(entry + 6);
    if ((type & N_TYPE) !== N_UNDF || !(type & N_EXT)) continue;
    const ordinal = (desc >> 8) & 0xff;
    const library = ordered[ordinal - 1];
    if (!library) continue;
    const start = slice.sliceOffset + stroff + strx;
    let end = start;
    while (end < buf.length && buf[end] !== 0) end++;
    const name = buf.slice(start, end).toString('utf8');
    if (!name) continue;
    if (!groups.has(library)) groups.set(library, []);
    groups.get(library).push(name);
  }
  for (const list of groups.values()) list.sort();
  return groups;
}

// Symbols bound by flat lookup rather than from a named library. No load
// command mentions them, so there is nothing to repoint: dyld searches the
// images already in the process, and the only fix is to have one of them define
// the symbol by the time the addon loads.
function flatUndefinedSymbols(buf, slice) {
  const found = [];
  if (!slice.symtab) return found;
  const ordered = slice.dylibOrder || [];
  const { symoff, nsyms, stroff } = slice.symtab;
  for (let i = 0; i < nsyms; i++) {
    const entry = slice.sliceOffset + symoff + i * 16;
    if (entry + 16 > buf.length) break;
    const strx = buf.readUInt32LE(entry);
    const type = buf.readUInt8(entry + 4);
    const desc = buf.readUInt16LE(entry + 6);
    if ((type & N_TYPE) !== N_UNDF || !(type & N_EXT)) continue;
    if (ordered[((desc >> 8) & 0xff) - 1]) continue;
    const start = slice.sliceOffset + stroff + strx;
    let end = start;
    while (end < buf.length && buf[end] !== 0) end++;
    const name = buf.slice(start, end).toString('utf8');
    if (name) found.push(name);
  }
  return found.sort();
}

// In-place edits. Both keep every load command the same size, so no offsets in
// the file move and no relocation is needed.

// Repoints a dylib load command. The replacement must fit the existing command,
// which is why stubs are placed beside the binary and referenced via
// @loader_path — that path is shorter than the /System/... one it replaces.
function rewriteDylibPath(buf, slice, oldPath, newPath) {
  const ncmds = buf.readUInt32LE(slice.sliceOffset + 16);
  let cursor = slice.sliceOffset + 32;
  for (let i = 0; i < ncmds; i++) {
    const cmd = buf.readUInt32LE(cursor);
    const cmdsize = buf.readUInt32LE(cursor + 4);
    if (cmdsize < 8) break;
    if (cmd === LC_LOAD_DYLIB || cmd === LC_LOAD_WEAK_DYLIB || cmd === LC_REEXPORT_DYLIB) {
      const nameOffset = buf.readUInt32LE(cursor + 8);
      const start = cursor + nameOffset;
      let end = start;
      while (end < cursor + cmdsize && buf[end] !== 0) end++;
      if (buf.slice(start, end).toString('utf8') === oldPath) {
        const capacity = cmdsize - nameOffset;
        const bytes = Buffer.from(newPath, 'utf8');
        if (bytes.length + 1 > capacity) {
          throw new Error(
            `replacement path too long (${bytes.length + 1} > ${capacity}) for ${oldPath}`);
        }
        buf.fill(0, start, cursor + cmdsize);
        bytes.copy(buf, start);
        // dyld refuses the load if the stub's compatibility version is lower
        // than the one recorded here, so the requirement is dropped to 0.0.0.
        buf.writeUInt32LE(0, cursor + 20);
        return true;
      }
    }
    cursor += cmdsize;
  }
  return false;
}

// Lowers LC_BUILD_VERSION's minimum OS so dyld stops objecting to the load.
function setMinimumOS(buf, slice, major, minor, patch) {
  const ncmds = buf.readUInt32LE(slice.sliceOffset + 16);
  let cursor = slice.sliceOffset + 32;
  for (let i = 0; i < ncmds; i++) {
    const cmd = buf.readUInt32LE(cursor);
    const cmdsize = buf.readUInt32LE(cursor + 4);
    if (cmdsize < 8) break;
    if (cmd === LC_BUILD_VERSION) {
      buf.writeUInt32LE(((major & 0xffff) << 16) | ((minor & 0xff) << 8) | (patch & 0xff), cursor + 12);
      return true;
    }
    cursor += cmdsize;
  }
  return false;
}

// Lists the segments and which ObjC metadata sections each carries.
function segments(buf, slice) {
  const ncmds = buf.readUInt32LE(slice.sliceOffset + 16);
  const out = [];
  let cursor = slice.sliceOffset + 32;
  for (let i = 0; i < ncmds; i++) {
    const cmd = buf.readUInt32LE(cursor);
    const cmdsize = buf.readUInt32LE(cursor + 4);
    if (cmdsize < 8) break;
    if (cmd === LC_SEGMENT_64) {
      const name = buf.slice(cursor + 8, cursor + 24).toString('utf8').replace(/\0+$/, '');
      const sectionCount = buf.readUInt32LE(cursor + 64);
      const sections = [];
      for (let k = 0; k < sectionCount; k++) {
        const base = cursor + 72 + k * 80;
        sections.push(buf.slice(base, base + 16).toString('utf8').replace(/\0+$/, ''));
      }
      out.push({ name, offset: cursor, sectionCount, sections });
    }
    cursor += cmdsize;
  }
  return out;
}

// Renames a segment in place, including the copy of the name each of its
// section headers carries. Both names must fit the fixed 16-byte field.
function renameSegment(buf, slice, from, to) {
  const target = segments(buf, slice).find((segment) => segment.name === from);
  if (!target) return false;
  const write = (at) => {
    buf.fill(0, at, at + 16);
    buf.write(to, at, 'utf8');
  };
  write(target.offset + 8);
  for (let k = 0; k < target.sectionCount; k++) {
    write(target.offset + 72 + k * 80 + 16);   // section header's segname
  }
  return true;
}

function inspect(filePath) {
  const buf = fs.readFileSync(filePath);
  const found = [];
  for (const slice of slices(buf)) {
    const parsed = readSlice(buf, slice.offset);
    if (parsed) found.push(parsed);
  }
  return { path: filePath, slices: found };
}

// The slice this machine can actually run.
function nativeSlice(info) {
  return info.slices.find((s) => s.cpuType === CPU_TYPE_X86_64) || info.slices[0] || null;
}

// Frameworks and dylibs a load command names that are absent from this system.
function missingDependencies(slice) {
  const all = [...slice.dylibs, ...slice.weakDylibs];
  return all.filter((dep) => !dep.startsWith('@') && !fs.existsSync(dep));
}

module.exports = {
  inspect, nativeSlice, missingDependencies, formatVersion, undefinedSymbolsByLibrary,
  flatUndefinedSymbols, rewriteDylibPath, setMinimumOS, segments, renameSegment,
  CPU_TYPE_X86_64, CPU_TYPE_ARM64,
};
