#include "MachOWriter.h"

#include <cstring>
#include <fstream>
#include <unordered_map>

namespace trypillia::aot::object
{

// =============================================================
// Mach-O 64-bit constants (x86-64)
// =============================================================

static constexpr uint32_t MH_MAGIC_64 = 0xfeedfacfu;
static constexpr uint32_t CPU_TYPE_X86_64 = 0x01000007u;
static constexpr uint32_t CPU_SUBTYPE_X86_64_ALL = 3u;
static constexpr uint32_t CPU_TYPE_ARM64 = 0x0100000Cu;
static constexpr uint32_t CPU_SUBTYPE_ARM64_ALL = 0u;
static constexpr uint32_t MH_OBJECT = 1u;
static constexpr uint32_t MH_SUBSECTIONS_VIA_SYMBOLS = 0x00002000u;

static constexpr uint32_t LC_SYMTAB = 0x2u;
static constexpr uint32_t LC_SEGMENT_64 = 0x19u;
static constexpr uint32_t LC_BUILD_VERSION = 0x32u;

static constexpr uint32_t VM_PROT_READ = 0x1u;
static constexpr uint32_t VM_PROT_WRITE = 0x2u;
static constexpr uint32_t VM_PROT_EXECUTE = 0x4u;

static constexpr uint32_t S_REGULAR = 0x0u;
static constexpr uint32_t S_ATTR_PURE_INSTRUCTIONS = 0x80000000u;
static constexpr uint32_t S_ATTR_SOME_INSTRUCTIONS = 0x00000400u;

static constexpr uint32_t PLATFORM_MACOS = 1u;

// nlist_64 n_type flags
static constexpr uint8_t N_EXT = 0x01u;
static constexpr uint8_t N_UNDF = 0x00u;
static constexpr uint8_t N_SECT = 0x0eu;

// x86-64 Mach-O relocation types
static constexpr uint32_t X86_64_RELOC_UNSIGNED = 0u;
static constexpr uint32_t X86_64_RELOC_SIGNED = 1u;
static constexpr uint32_t X86_64_RELOC_BRANCH = 2u;

// ARM64 Mach-O relocation types
static constexpr uint32_t ARM64_RELOC_UNSIGNED = 0u;
static constexpr uint32_t ARM64_RELOC_BRANCH26 = 2u;
static constexpr uint32_t ARM64_RELOC_PAGE21 = 3u;
static constexpr uint32_t ARM64_RELOC_PAGEOFF12 = 4u;

struct MachHeader64
{
    uint32_t magic;
    uint32_t cputype;
    uint32_t cpusubtype;
    uint32_t filetype;
    uint32_t ncmds;
    uint32_t sizeofcmds;
    uint32_t flags;
    uint32_t reserved;
};

struct SegmentCommand64
{
    uint32_t cmd;
    uint32_t cmdsize;
    char segname[16];
    uint64_t vmaddr;
    uint64_t vmsize;
    uint64_t fileoff;
    uint64_t filesize;
    uint32_t maxprot;
    uint32_t initprot;
    uint32_t nsects;
    uint32_t flags;
};

struct Section64
{
    char sectname[16];
    char segname[16];
    uint64_t addr;
    uint64_t size;
    uint32_t offset;
    uint32_t align;
    uint32_t reloff;
    uint32_t nreloc;
    uint32_t flags;
    uint32_t reserved1;
    uint32_t reserved2;
    uint32_t reserved3;
};

struct BuildVersionCommand
{
    uint32_t cmd;
    uint32_t cmdsize;
    uint32_t platform;
    uint32_t minos;
    uint32_t sdk;
    uint32_t ntools;
};

struct SymtabCommand
{
    uint32_t cmd;
    uint32_t cmdsize;
    uint32_t symoff;
    uint32_t nsyms;
    uint32_t stroff;
    uint32_t strsize;
};

struct RelocationInfo
{
    int32_t r_address;
    uint32_t r_packed; // symbolnum:24 | pcrel:1 | length:2 | extern:1 | type:4
};

struct Nlist64
{
    uint32_t n_strx;
    uint8_t n_type;
    uint8_t n_sect;
    uint16_t n_desc;
    uint64_t n_value;
};

static uint32_t packReloc(uint32_t symIdx, bool pcrel, uint32_t length, bool isExtern, uint32_t type)
{
    return (symIdx & 0x00ffffffu) | ((pcrel ? 1u : 0u) << 24) | ((length & 0x3u) << 25) |
           ((isExtern ? 1u : 0u) << 27) | ((type & 0xfu) << 28);
}

static size_t alignUp(size_t v, size_t a)
{
    return (v + a - 1) & ~(a - 1);
}

static void writeStruct(std::ofstream &out, const void *ptr, size_t size)
{
    out.write(reinterpret_cast<const char *>(ptr), static_cast<std::streamsize>(size));
}

static void writePad(std::ofstream &out, size_t count)
{
    static const uint8_t zeros[16] = {0};
    while (count > 0)
    {
        size_t chunk = count < sizeof(zeros) ? count : sizeof(zeros);
        out.write(reinterpret_cast<const char *>(zeros), static_cast<std::streamsize>(chunk));
        count -= chunk;
    }
}

struct MachOStrtab
{
    std::vector<uint8_t> bytes;
    std::unordered_map<std::string, uint32_t> offsets;

    MachOStrtab()
    {
        bytes.push_back(0); // Mach-O string table starts with NUL
    }

    uint32_t intern(const std::string &s)
    {
        auto it = offsets.find(s);
        if (it != offsets.end())
            return it->second;
        uint32_t off = static_cast<uint32_t>(bytes.size());
        bytes.insert(bytes.end(), s.begin(), s.end());
        bytes.push_back(0);
        offsets[s] = off;
        return off;
    }
};

bool MachOWriter::write(const std::string &path, const x64::BackendResult &func,
                        const std::vector<Symbol> &extraUndefined, std::string &err, TargetArch arch)
{
    return write(path, std::vector<x64::BackendResult>{func}, extraUndefined, err, arch);
}

bool MachOWriter::write(const std::string &path, const std::vector<x64::BackendResult> &funcs,
                        const std::vector<Symbol> &extraUndefined, std::string &err, TargetArch arch)
{
    if (funcs.empty())
    {
        err = "cannot write Mach-O object with no functions";
        return false;
    }

    std::ofstream out(path, std::ios::binary);
    if (!out.is_open())
    {
        err = "could not open output: " + path;
        return false;
    }

    // ---- Assemble __TEXT,__text and __TEXT,__const ----
    std::vector<uint8_t> textData;
    std::vector<uint64_t> funcOffsets;
    funcOffsets.reserve(funcs.size());
    for (const auto &fn : funcs)
    {
        if (textData.size() % 16)
        {
            size_t pad = 16 - (textData.size() % 16);
            if (arch == TargetArch::AArch64)
            {
                static const uint8_t arm64Nop[4] = {0x1F, 0x20, 0x03, 0xD5};
                while (pad >= 4)
                {
                    textData.insert(textData.end(), arm64Nop, arm64Nop + 4);
                    pad -= 4;
                }
                textData.insert(textData.end(), pad, 0);
            }
            else
            {
                textData.insert(textData.end(), pad, 0x90);
            }
        }
        funcOffsets.push_back(textData.size());
        textData.insert(textData.end(), fn.code.begin(), fn.code.end());
    }

    std::vector<uint8_t> constData;
    std::vector<std::pair<std::string, uint64_t>> constSymbols;
    std::unordered_map<std::string, uint64_t> constSeen;
    for (const auto &fn : funcs)
    {
        for (const auto &rod : fn.rodata)
        {
            if (constSeen.count(rod.symbol))
                continue;
            uint64_t rodOff = constData.size();
            constSeen[rod.symbol] = rodOff;
            constSymbols.push_back({rod.symbol, rodOff});
            constData.insert(constData.end(), rod.data.begin(), rod.data.end());
            if (constData.size() % 8)
            {
                size_t pad = 8 - (constData.size() % 8);
                constData.insert(constData.end(), pad, 0);
            }
        }
    }

    bool hasConst = !constData.empty();
    uint32_t nsects = hasConst ? 2u : 1u;

    uint64_t textVmAddr = 0;
    uint64_t constVmAddr = alignUp(textData.size(), 8);
    uint64_t segmentVmSize = hasConst ? (constVmAddr + constData.size()) : textData.size();

    // ---- Build symbol table (locals first, then defined globals, then undefined externals) ----
    MachOStrtab strtab;
    std::vector<Nlist64> symbols;
    std::unordered_map<std::string, uint32_t> symIdx;

    // 1. Local rodata symbols (section 2: __TEXT,__const)
    for (const auto &cs : constSymbols)
    {
        Nlist64 sym{};
        sym.n_strx = strtab.intern("L" + cs.first);
        sym.n_type = N_SECT; // local symbol in section
        sym.n_sect = 2;
        sym.n_desc = 0;
        sym.n_value = constVmAddr + cs.second;
        symIdx[cs.first] = static_cast<uint32_t>(symbols.size());
        symbols.push_back(sym);
    }

    // 2. Global defined function symbols (section 1: __TEXT,__text)
    for (size_t k = 0; k < funcs.size(); ++k)
    {
        const auto &fn = funcs[k];
        if (symIdx.count(fn.entrySymbol))
        {
            err = "duplicate function symbol in Mach-O object: " + fn.entrySymbol;
            return false;
        }
        Nlist64 sym{};
        sym.n_strx = strtab.intern("_" + fn.entrySymbol);
        sym.n_type = N_SECT | N_EXT;
        sym.n_sect = 1;
        sym.n_desc = 0;
        sym.n_value = textVmAddr + funcOffsets[k];
        symIdx[fn.entrySymbol] = static_cast<uint32_t>(symbols.size());
        symbols.push_back(sym);
    }

    // 3. Undefined external symbols (helpers in libtrypillia_rt / libtrypillia_core)
    for (const auto &us : extraUndefined)
    {
        if (symIdx.count(us.name))
            continue;
        Nlist64 sym{};
        sym.n_strx = strtab.intern("_" + us.name);
        sym.n_type = N_UNDF | N_EXT;
        sym.n_sect = 0;
        sym.n_desc = 0;
        sym.n_value = 0;
        symIdx[us.name] = static_cast<uint32_t>(symbols.size());
        symbols.push_back(sym);
    }

    // ---- Build __text relocations and apply in-place Mach-O addends ----
    std::vector<RelocationInfo> textRelocs;
    for (size_t k = 0; k < funcs.size(); ++k)
    {
        const auto &fn = funcs[k];
        for (const auto &r : fn.relocs)
        {
            auto it = symIdx.find(r.symbol);
            if (it == symIdx.end())
            {
                err = "relocation against unknown symbol: " + r.symbol;
                return false;
            }
            size_t loc = static_cast<size_t>(funcOffsets[k]) + r.offset;
            RelocationInfo ri{};
            ri.r_address = static_cast<int32_t>(loc);

            if (r.kind == x64::RelocKind::R_X86_64_PC32)
            {
                if (loc + 4 > textData.size())
                {
                    err = "PC32 relocation out of bounds in Mach-O __text";
                    return false;
                }
                // CALL rel32 (0xE8) uses X86_64_RELOC_BRANCH; RIP-relative LEA/MOV uses X86_64_RELOC_SIGNED.
                bool isCall = (loc > 0 && textData[loc - 1] == 0xE8);
                uint32_t rType = isCall ? X86_64_RELOC_BRANCH : X86_64_RELOC_SIGNED;
                // ELF R_X86_64_PC32 encodes addend = -4 for 0 displacement; Mach-O implicit addend is relative to loc + 4.
                int32_t implicitAddend = static_cast<int32_t>(r.addend + 4);
                std::memcpy(&textData[loc], &implicitAddend, sizeof(int32_t));
                ri.r_packed = packReloc(it->second, true, 2, true, rType);
            }
            else if (r.kind == x64::RelocKind::R_X86_64_64 || r.kind == x64::RelocKind::R_AARCH64_ABS64)
            {
                if (loc + 8 > textData.size())
                {
                    err = "64-bit relocation out of bounds in Mach-O __text";
                    return false;
                }
                int64_t implicitAddend = r.addend;
                std::memcpy(&textData[loc], &implicitAddend, sizeof(int64_t));
                uint32_t rType = (arch == TargetArch::AArch64) ? ARM64_RELOC_UNSIGNED : X86_64_RELOC_UNSIGNED;
                ri.r_packed = packReloc(it->second, false, 3, true, rType);
            }
            else if (r.kind == x64::RelocKind::R_AARCH64_CALL26)
            {
                if (loc + 4 > textData.size())
                {
                    err = "BRANCH26 relocation out of bounds in Mach-O __text";
                    return false;
                }
                ri.r_packed = packReloc(it->second, true, 2, true, ARM64_RELOC_BRANCH26);
            }
            else if (r.kind == x64::RelocKind::R_AARCH64_ADR_PREL_PG_HI21)
            {
                if (loc + 4 > textData.size())
                {
                    err = "PAGE21 relocation out of bounds in Mach-O __text";
                    return false;
                }
                ri.r_packed = packReloc(it->second, true, 2, true, ARM64_RELOC_PAGE21);
            }
            else if (r.kind == x64::RelocKind::R_AARCH64_ADD_ABS_LO12_NC)
            {
                if (loc + 4 > textData.size())
                {
                    err = "PAGEOFF12 relocation out of bounds in Mach-O __text";
                    return false;
                }
                ri.r_packed = packReloc(it->second, false, 2, true, ARM64_RELOC_PAGEOFF12);
            }
            else
            {
                err = "unsupported relocation kind for Mach-O";
                return false;
            }
            textRelocs.push_back(ri);
        }
    }

    // Pad string table to 8 bytes
    while (strtab.bytes.size() % 8)
    {
        strtab.bytes.push_back(0);
    }

    // ---- Compute file layout ----
    uint32_t segCmdSize = static_cast<uint32_t>(sizeof(SegmentCommand64) + nsects * sizeof(Section64));
    uint32_t buildVerSize = static_cast<uint32_t>(sizeof(BuildVersionCommand));
    uint32_t symtabSize = static_cast<uint32_t>(sizeof(SymtabCommand));
    uint32_t sizeofcmds = segCmdSize + buildVerSize + symtabSize;

    size_t headersEnd = sizeof(MachHeader64) + sizeofcmds;
    size_t textFileOff = alignUp(headersEnd, 16);
    size_t constFileOff = alignUp(textFileOff + textData.size(), 8);
    size_t segFileSize = hasConst ? ((constFileOff - textFileOff) + constData.size()) : textData.size();

    size_t relocFileOff = alignUp(textFileOff + segFileSize, 8);
    size_t symFileOff = alignUp(relocFileOff + textRelocs.size() * sizeof(RelocationInfo), 8);
    size_t strFileOff = symFileOff + symbols.size() * sizeof(Nlist64);

    // ---- Write Mach-O header ----
    MachHeader64 hdr{};
    hdr.magic = MH_MAGIC_64;
    hdr.cputype = (arch == TargetArch::AArch64) ? CPU_TYPE_ARM64 : CPU_TYPE_X86_64;
    hdr.cpusubtype = (arch == TargetArch::AArch64) ? CPU_SUBTYPE_ARM64_ALL : CPU_SUBTYPE_X86_64_ALL;
    hdr.filetype = MH_OBJECT;
    hdr.ncmds = 3;
    hdr.sizeofcmds = sizeofcmds;
    hdr.flags = MH_SUBSECTIONS_VIA_SYMBOLS;
    hdr.reserved = 0;
    writeStruct(out, &hdr, sizeof(hdr));

    // ---- Write LC_SEGMENT_64 ----
    SegmentCommand64 seg{};
    seg.cmd = LC_SEGMENT_64;
    seg.cmdsize = segCmdSize;
    seg.vmaddr = 0;
    seg.vmsize = segmentVmSize;
    seg.fileoff = textFileOff;
    seg.filesize = segFileSize;
    seg.maxprot = VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE;
    seg.initprot = VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE;
    seg.nsects = nsects;
    seg.flags = 0;
    writeStruct(out, &seg, sizeof(seg));

    // Section 1: __TEXT,__text
    Section64 textSect{};
    std::memcpy(textSect.sectname, "__text", 6);
    std::memcpy(textSect.segname, "__TEXT", 6);
    textSect.addr = textVmAddr;
    textSect.size = textData.size();
    textSect.offset = static_cast<uint32_t>(textFileOff);
    textSect.align = 4; // 2^4 = 16 bytes
    textSect.reloff = textRelocs.empty() ? 0u : static_cast<uint32_t>(relocFileOff);
    textSect.nreloc = static_cast<uint32_t>(textRelocs.size());
    textSect.flags = S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS;
    writeStruct(out, &textSect, sizeof(textSect));

    // Section 2: __TEXT,__const (rodata)
    if (hasConst)
    {
        Section64 constSect{};
        std::memcpy(constSect.sectname, "__const", 7);
        std::memcpy(constSect.segname, "__TEXT", 6);
        constSect.addr = constVmAddr;
        constSect.size = constData.size();
        constSect.offset = static_cast<uint32_t>(constFileOff);
        constSect.align = 3; // 2^3 = 8 bytes
        constSect.reloff = 0;
        constSect.nreloc = 0;
        constSect.flags = S_REGULAR;
        writeStruct(out, &constSect, sizeof(constSect));
    }

    // ---- Write LC_BUILD_VERSION ----
    BuildVersionCommand bv{};
    bv.cmd = LC_BUILD_VERSION;
    bv.cmdsize = buildVerSize;
    bv.platform = PLATFORM_MACOS;
    bv.minos = (11u << 16); // macOS 11.0.0
    bv.sdk = (11u << 16);
    bv.ntools = 0;
    writeStruct(out, &bv, sizeof(bv));

    // ---- Write LC_SYMTAB ----
    SymtabCommand st{};
    st.cmd = LC_SYMTAB;
    st.cmdsize = symtabSize;
    st.symoff = static_cast<uint32_t>(symFileOff);
    st.nsyms = static_cast<uint32_t>(symbols.size());
    st.stroff = static_cast<uint32_t>(strFileOff);
    st.strsize = static_cast<uint32_t>(strtab.bytes.size());
    writeStruct(out, &st, sizeof(st));

    // ---- Write section payloads ----
    writePad(out, textFileOff - headersEnd);
    if (!textData.empty())
    {
        writeStruct(out, textData.data(), textData.size());
    }
    if (hasConst)
    {
        writePad(out, constFileOff - (textFileOff + textData.size()));
        writeStruct(out, constData.data(), constData.size());
    }

    // ---- Write relocations ----
    writePad(out, relocFileOff - (textFileOff + segFileSize));
    for (const auto &ri : textRelocs)
    {
        writeStruct(out, &ri, sizeof(ri));
    }

    // ---- Write symbol table and string table ----
    writePad(out, symFileOff - (relocFileOff + textRelocs.size() * sizeof(RelocationInfo)));
    for (const auto &sym : symbols)
    {
        writeStruct(out, &sym, sizeof(sym));
    }
    writeStruct(out, strtab.bytes.data(), strtab.bytes.size());

    out.close();
    return true;
}

} // namespace trypillia::aot::object
