#include "ElfWriter.h"

#include <cstring>
#include <iostream>
#include <unordered_map>

namespace trypillia::aot::object
{

// =============================================================
// ELF64 constants (System V ABI, AMD64 supplement)
// =============================================================

// e_ident[EI_CLASS] / EI_DATA / EI_VERSION
static constexpr uint8_t ELFCLASS32 = 1;
static constexpr uint8_t ELFCLASS64 = 2;
static constexpr uint8_t ELFDATA2LSB = 1;
static constexpr uint8_t EV_CURRENT = 1;
static constexpr uint8_t ELFOSABI_NONE = 0;

// e_type
static constexpr uint16_t ET_REL = 1;

// e_machine / e_flags
static constexpr uint16_t EM_ARM = 40;
static constexpr uint16_t EM_X86_64 = 62;
static constexpr uint16_t EM_AARCH64 = 183;
static constexpr uint32_t EF_ARM_EABI_VER5 = 0x05000000u;

// e_version
static constexpr uint32_t EV = 1;

// SHT_*
static constexpr uint32_t SHT_NULL = 0;
static constexpr uint32_t SHT_PROGBITS = 1;
static constexpr uint32_t SHT_SYMTAB = 2;
static constexpr uint32_t SHT_STRTAB = 3;
static constexpr uint32_t SHT_RELA = 4;
static constexpr uint32_t SHT_REL = 9;
static constexpr uint32_t SHT_ARM_ATTRIBUTES = 0x70000003u;

// SHF_*
static constexpr uint64_t SHF_WRITE = 0x1;
static constexpr uint64_t SHF_ALLOC = 0x2;
static constexpr uint64_t SHF_EXECINSTR = 0x4;

// SHN_*
static constexpr uint16_t SHN_UNDEF = 0;

// STB_*
static constexpr uint8_t STB_LOCAL = 0;
static constexpr uint8_t STB_GLOBAL = 1;
static constexpr uint8_t STB_WEAK = 2;

// STT_*
static constexpr uint8_t STT_NOTYPE = 0;
static constexpr uint8_t STT_OBJECT = 1;
static constexpr uint8_t STT_FUNC = 2;
static constexpr uint8_t STT_SECTION = 3;
static constexpr uint8_t STT_FILE = 4;

static uint8_t stInfo(uint8_t binding, uint8_t type)
{
    return (binding << 4) | (type & 0xf);
}

struct Elf64Ehdr
{
    uint8_t e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
};

struct Elf64Shdr
{
    uint32_t sh_name;
    uint32_t sh_type;
    uint64_t sh_flags;
    uint64_t sh_addr;
    uint64_t sh_offset;
    uint64_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint64_t sh_addralign;
    uint64_t sh_entsize;
};

struct Elf64Sym
{
    uint32_t st_name;
    uint8_t st_info;
    uint8_t st_other;
    uint16_t st_shndx;
    uint64_t st_value;
    uint64_t st_size;
};

struct Elf64Rela
{
    uint64_t r_offset;
    uint64_t r_info;
    int64_t r_addend;
};

// Encode r_info: high 32 = symbol index, low 32 = type.
static uint64_t rInfo(uint32_t symIdx, uint32_t type)
{
    return (static_cast<uint64_t>(symIdx) << 32) | type;
}

// R_X86_64_*
static constexpr uint32_t R_X86_64_64 = 1;
static constexpr uint32_t R_X86_64_PC32 = 2;

// =============================================================
// String table helpers
// =============================================================
struct Strtab
{
    std::vector<uint8_t> bytes;
    std::unordered_map<std::string, uint32_t> offsets;

    Strtab()
    {
        bytes.push_back(0); // leading NUL
    }

    // Returns the offset of `s` within the table (creating it if
    // necessary). Always includes a trailing NUL terminator.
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

    size_t size() const
    {
        return bytes.size();
    }
};

// =============================================================
// Write helpers
// =============================================================
static void writeBytes(std::ofstream &out, const void *p, size_t n)
{
    out.write(reinterpret_cast<const char *>(p), n);
}

static void writeU16(std::ofstream &out, uint16_t v)
{
    out.put(static_cast<char>(v & 0xff));
    out.put(static_cast<char>((v >> 8) & 0xff));
}

static void writeU32(std::ofstream &out, uint32_t v)
{
    out.put(static_cast<char>(v & 0xff));
    out.put(static_cast<char>((v >> 8) & 0xff));
    out.put(static_cast<char>((v >> 16) & 0xff));
    out.put(static_cast<char>((v >> 24) & 0xff));
}

static void writeU64(std::ofstream &out, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        out.put(static_cast<char>((v >> (8 * i)) & 0xff));
}

static void writeEhdr(std::ofstream &out, const Elf64Ehdr &h)
{
    writeBytes(out, h.e_ident, 16);
    writeU16(out, h.e_type);
    writeU16(out, h.e_machine);
    writeU32(out, h.e_version);
    writeU64(out, h.e_entry);
    writeU64(out, h.e_phoff);
    writeU64(out, h.e_shoff);
    writeU32(out, h.e_flags);
    writeU16(out, h.e_ehsize);
    writeU16(out, h.e_phentsize);
    writeU16(out, h.e_phnum);
    writeU16(out, h.e_shentsize);
    writeU16(out, h.e_shnum);
    writeU16(out, h.e_shstrndx);
}

static void writeShdr(std::ofstream &out, const Elf64Shdr &s)
{
    writeU32(out, s.sh_name);
    writeU32(out, s.sh_type);
    writeU64(out, s.sh_flags);
    writeU64(out, s.sh_addr);
    writeU64(out, s.sh_offset);
    writeU64(out, s.sh_size);
    writeU32(out, s.sh_link);
    writeU32(out, s.sh_info);
    writeU64(out, s.sh_addralign);
    writeU64(out, s.sh_entsize);
}

static void writeSym(std::ofstream &out, const Elf64Sym &s)
{
    writeU32(out, s.st_name);
    out.put(static_cast<char>(s.st_info));
    out.put(static_cast<char>(s.st_other));
    writeU16(out, s.st_shndx);
    writeU64(out, s.st_value);
    writeU64(out, s.st_size);
}

static void writeRela(std::ofstream &out, const Elf64Rela &r)
{
    writeU64(out, r.r_offset);
    writeU64(out, r.r_info);
    writeU64(out, static_cast<uint64_t>(r.r_addend));
}

struct Elf32Sym
{
    uint32_t st_name;
    uint32_t st_value;
    uint32_t st_size;
    uint8_t st_info;
    uint8_t st_other;
    uint16_t st_shndx;
};

struct Elf32Rel
{
    uint32_t r_offset;
    uint32_t r_info;
};

static uint32_t rInfo32(uint32_t symIdx, uint32_t type)
{
    return (symIdx << 8) | (type & 0xffu);
}

static void writeElf32Shdr(std::ofstream &out, uint32_t name, uint32_t type, uint32_t flags, uint32_t addr,
                           uint32_t offset, uint32_t size, uint32_t link, uint32_t info, uint32_t addralign,
                           uint32_t entsize)
{
    writeU32(out, name);
    writeU32(out, type);
    writeU32(out, flags);
    writeU32(out, addr);
    writeU32(out, offset);
    writeU32(out, size);
    writeU32(out, link);
    writeU32(out, info);
    writeU32(out, addralign);
    writeU32(out, entsize);
}

static void writePad8(std::ofstream &out, size_t size)
{
    if (size % 8)
    {
        uint8_t pad[8] = {0};
        out.write(reinterpret_cast<const char *>(pad), 8 - (size % 8));
    }
}

static uint32_t alignUp8(uint32_t off)
{
    return (off + 7u) & ~7u;
}

static bool writeElf32Arm(const std::string &path, const std::vector<BackendResult> &funcs,
                          const std::vector<Symbol> &extraUndefined, std::string &err)
{
    std::ofstream out(path, std::ios::binary);
    if (!out.is_open())
    {
        err = "could not open output: " + path;
        return false;
    }

    Strtab shstrtab;
    Strtab strtab;
    shstrtab.intern("");
    uint32_t sh_text = shstrtab.intern(".text");
    uint32_t sh_rel = shstrtab.intern(".rel.text");
    uint32_t sh_rodata = shstrtab.intern(".rodata");
    uint32_t sh_symtab = shstrtab.intern(".symtab");
    uint32_t sh_strtab = shstrtab.intern(".strtab");
    uint32_t sh_shstrtab = shstrtab.intern(".shstrtab");
    uint32_t sh_gnustack = shstrtab.intern(".note.GNU-stack");
    uint32_t sh_armattrs = shstrtab.intern(".ARM.attributes");

    strtab.intern("");

    std::vector<Elf32Sym> symbols;
    std::unordered_map<std::string, uint32_t> symIdx;

    // 0: UNDEF null symbol
    symbols.push_back(Elf32Sym{0, 0, 0, stInfo(STB_LOCAL, STT_NOTYPE), 0, SHN_UNDEF});
    symIdx[""] = 0;

    // 1: STT_FILE
    symbols.push_back(Elf32Sym{strtab.intern("trypillia_aot.c"), 0, 0, stInfo(STB_LOCAL, STT_FILE), 0, SHN_UNDEF});

    // 2: .text STT_SECTION
    uint32_t textSectionSymIdx = static_cast<uint32_t>(symbols.size());
    symbols.push_back(Elf32Sym{strtab.intern(".text"), 0, 0, stInfo(STB_LOCAL, STT_SECTION), 0, 1});

    // 3: .rodata STT_SECTION
    uint32_t rodataSectionSymIdx = static_cast<uint32_t>(symbols.size());
    symbols.push_back(Elf32Sym{strtab.intern(".rodata"), 0, 0, stInfo(STB_LOCAL, STT_SECTION), 0, 3});
    (void)textSectionSymIdx;
    (void)rodataSectionSymIdx;

    std::vector<uint8_t> textData;
    std::vector<uint32_t> funcOffsets;
    funcOffsets.reserve(funcs.size());
    static const uint8_t arm32Nop[4] = {0x00, 0xF0, 0x20, 0xE3};
    for (const auto &fn : funcs)
    {
        if (textData.size() % 16)
        {
            size_t pad = 16 - (textData.size() % 16);
            while (pad >= 4)
            {
                textData.insert(textData.end(), arm32Nop, arm32Nop + 4);
                pad -= 4;
            }
            textData.insert(textData.end(), pad, 0);
        }
        funcOffsets.push_back(static_cast<uint32_t>(textData.size()));
        textData.insert(textData.end(), fn.code.begin(), fn.code.end());
    }

    std::vector<uint8_t> rodataData;
    std::vector<std::pair<std::string, uint32_t>> rodataSymbols;
    std::unordered_map<std::string, uint32_t> rodataSeen;
    for (const auto &fn : funcs)
    {
        for (const auto &rod : fn.rodata)
        {
            if (rodataSeen.count(rod.symbol))
                continue;
            uint32_t rodOff = static_cast<uint32_t>(rodataData.size());
            rodataSeen[rod.symbol] = rodOff;
            rodataSymbols.push_back({rod.symbol, rodOff});
            rodataData.insert(rodataData.end(), rod.data.begin(), rod.data.end());
            if (rodataData.size() % 8)
                rodataData.insert(rodataData.end(), 8 - (rodataData.size() % 8), 0);
        }
    }

    const uint16_t idx_text = 1;
    const uint16_t idx_rel = 2;
    const uint16_t idx_rodata = 3;
    const uint16_t idx_symtab = 4;
    const uint16_t idx_strtab = 5;
    const uint16_t idx_shstrtab = 6;
    const uint16_t total_sections = 9;
    (void)idx_rel;

    // Local rodata symbols (must precede GLOBAL symbols)
    for (const auto &rs : rodataSymbols)
    {
        Elf32Sym s{};
        s.st_name = strtab.intern(rs.first);
        s.st_value = rs.second;
        s.st_size = 0;
        s.st_info = stInfo(STB_LOCAL, STT_OBJECT);
        s.st_other = 0;
        s.st_shndx = idx_rodata;
        symbols.push_back(s);
        symIdx[rs.first] = static_cast<uint32_t>(symbols.size()) - 1;
    }

    // Global function symbols
    for (size_t k = 0; k < funcs.size(); ++k)
    {
        const auto &fn = funcs[k];
        if (symIdx.count(fn.entrySymbol))
        {
            err = "duplicate function symbol in ELF object: " + fn.entrySymbol;
            return false;
        }
        Elf32Sym s{};
        s.st_name = strtab.intern(fn.entrySymbol);
        s.st_value = funcOffsets[k];
        s.st_size = static_cast<uint32_t>(fn.code.size());
        s.st_info = stInfo(STB_GLOBAL, STT_FUNC);
        s.st_other = 0;
        s.st_shndx = idx_text;
        symbols.push_back(s);
        symIdx[fn.entrySymbol] = static_cast<uint32_t>(symbols.size()) - 1;
    }

    // Undefined external symbols
    for (const auto &us : extraUndefined)
    {
        if (symIdx.count(us.name))
            continue;
        Elf32Sym s{};
        s.st_name = strtab.intern(us.name);
        s.st_value = 0;
        s.st_size = 0;
        s.st_info = stInfo(STB_GLOBAL, STT_NOTYPE);
        s.st_other = 0;
        s.st_shndx = SHN_UNDEF;
        symbols.push_back(s);
        symIdx[us.name] = static_cast<uint32_t>(symbols.size()) - 1;
    }

    // Relocations (.rel.text)
    std::vector<Elf32Rel> relText;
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
            Elf32Rel er{};
            er.r_offset = funcOffsets[k] + static_cast<uint32_t>(r.offset);
            er.r_info = rInfo32(it->second, static_cast<uint32_t>(r.kind));
            relText.push_back(er);
        }
    }

    // Serialize .symtab and .rel.text explicitly
    std::vector<uint8_t> symtabData;
    symtabData.reserve(symbols.size() * 16);
    auto pushU32Vec = [](std::vector<uint8_t> &v, uint32_t val) {
        v.push_back(static_cast<uint8_t>(val & 0xff));
        v.push_back(static_cast<uint8_t>((val >> 8) & 0xff));
        v.push_back(static_cast<uint8_t>((val >> 16) & 0xff));
        v.push_back(static_cast<uint8_t>((val >> 24) & 0xff));
    };
    auto pushU16Vec = [](std::vector<uint8_t> &v, uint16_t val) {
        v.push_back(static_cast<uint8_t>(val & 0xff));
        v.push_back(static_cast<uint8_t>((val >> 8) & 0xff));
    };
    for (const auto &s : symbols)
    {
        pushU32Vec(symtabData, s.st_name);
        pushU32Vec(symtabData, s.st_value);
        pushU32Vec(symtabData, s.st_size);
        symtabData.push_back(s.st_info);
        symtabData.push_back(s.st_other);
        pushU16Vec(symtabData, s.st_shndx);
    }

    std::vector<uint8_t> relData;
    relData.reserve(relText.size() * 8);
    for (const auto &r : relText)
    {
        pushU32Vec(relData, r.r_offset);
        pushU32Vec(relData, r.r_info);
    }

    // ARMv7-A + VFPv3-D16 + hard-float (Tag_ABI_VFP_args = 1) EABI attributes
    static const uint8_t armAttrs[33] = {
        0x41, 0x20, 0x00, 0x00, 0x00, 'a', 'e', 'a', 'b', 'i', 0x00,
        0x01, 0x16, 0x00, 0x00, 0x00,
        0x05, '7', '-', 'A', 0x00,
        0x06, 0x0a,
        0x07, 0x41,
        0x08, 0x01,
        0x09, 0x02,
        0x0a, 0x04,
        0x1c, 0x01,
    };

    // Layout section offsets (aligned to 8 bytes; 52-byte header padded to 56)
    uint32_t off = alignUp8(52u);
    uint32_t off_text = off;
    off = alignUp8(off + static_cast<uint32_t>(textData.size()));
    uint32_t off_rel = off;
    off = alignUp8(off + static_cast<uint32_t>(relData.size()));
    uint32_t off_rodata = off;
    off = alignUp8(off + static_cast<uint32_t>(rodataData.size()));
    uint32_t off_symtab = off;
    off = alignUp8(off + static_cast<uint32_t>(symtabData.size()));
    uint32_t off_strtab = off;
    off = alignUp8(off + static_cast<uint32_t>(strtab.bytes.size()));
    uint32_t off_shstrtab = off;
    off = alignUp8(off + static_cast<uint32_t>(shstrtab.bytes.size()));
    uint32_t off_armattrs = off;
    off = alignUp8(off + static_cast<uint32_t>(sizeof(armAttrs)));
    uint32_t off_shdrs = off;

    // Write 52-byte ELF32 header + 4-byte alignment padding
    const uint8_t e_ident[16] = {0x7f, 'E', 'L', 'F', ELFCLASS32, ELFDATA2LSB, EV_CURRENT, ELFOSABI_NONE};
    writeBytes(out, e_ident, 16);
    writeU16(out, ET_REL);
    writeU16(out, EM_ARM);
    writeU32(out, EV);
    writeU32(out, 0);               // e_entry
    writeU32(out, 0);               // e_phoff
    writeU32(out, off_shdrs);       // e_shoff
    writeU32(out, EF_ARM_EABI_VER5);// e_flags
    writeU16(out, 52);              // e_ehsize
    writeU16(out, 0);               // e_phentsize
    writeU16(out, 0);               // e_phnum
    writeU16(out, 40);              // e_shentsize
    writeU16(out, total_sections);  // e_shnum
    writeU16(out, idx_shstrtab);    // e_shstrndx
    writePad8(out, 52);

    // Write sections
    out.write(reinterpret_cast<const char *>(textData.data()), textData.size());
    writePad8(out, textData.size());
    out.write(reinterpret_cast<const char *>(relData.data()), relData.size());
    writePad8(out, relData.size());
    out.write(reinterpret_cast<const char *>(rodataData.data()), rodataData.size());
    writePad8(out, rodataData.size());
    out.write(reinterpret_cast<const char *>(symtabData.data()), symtabData.size());
    writePad8(out, symtabData.size());
    out.write(reinterpret_cast<const char *>(strtab.bytes.data()), strtab.bytes.size());
    writePad8(out, strtab.bytes.size());
    out.write(reinterpret_cast<const char *>(shstrtab.bytes.data()), shstrtab.bytes.size());
    writePad8(out, shstrtab.bytes.size());
    out.write(reinterpret_cast<const char *>(armAttrs), sizeof(armAttrs));
    writePad8(out, sizeof(armAttrs));

    uint32_t firstGlobal = 0;
    for (const auto &sym : symbols)
    {
        if ((sym.st_info >> 4) == STB_LOCAL)
            firstGlobal++;
        else
            break;
    }

    // Write 9 ELF32 section headers (40 bytes each)
    writeElf32Shdr(out, 0, SHT_NULL, 0, 0, 0, 0, 0, 0, 0, 0);
    writeElf32Shdr(out, sh_text, SHT_PROGBITS, static_cast<uint32_t>(SHF_ALLOC | SHF_EXECINSTR), 0, off_text,
                   static_cast<uint32_t>(textData.size()), 0, 0, 16, 0);
    writeElf32Shdr(out, sh_rel, SHT_REL, 0, 0, off_rel, static_cast<uint32_t>(relData.size()), idx_symtab, idx_text,
                   4, 8);
    writeElf32Shdr(out, sh_rodata, SHT_PROGBITS, static_cast<uint32_t>(SHF_ALLOC), 0, off_rodata,
                   static_cast<uint32_t>(rodataData.size()), 0, 0, 8, 0);
    writeElf32Shdr(out, sh_symtab, SHT_SYMTAB, 0, 0, off_symtab, static_cast<uint32_t>(symtabData.size()), idx_strtab,
                   firstGlobal, 4, 16);
    writeElf32Shdr(out, sh_strtab, SHT_STRTAB, 0, 0, off_strtab, static_cast<uint32_t>(strtab.bytes.size()), 0, 0, 1,
                   0);
    writeElf32Shdr(out, sh_shstrtab, SHT_STRTAB, 0, 0, off_shstrtab, static_cast<uint32_t>(shstrtab.bytes.size()), 0,
                   0, 1, 0);
    writeElf32Shdr(out, sh_gnustack, SHT_PROGBITS, 0, 0, off_shdrs, 0, 0, 0, 1, 0);
    writeElf32Shdr(out, sh_armattrs, SHT_ARM_ATTRIBUTES, 0, 0, off_armattrs,
                   static_cast<uint32_t>(sizeof(armAttrs)), 0, 0, 1, 0);

    out.close();
    return true;
}

bool ElfWriter::write(const std::string &path, const BackendResult &func, const std::vector<Symbol> &extraUndefined,
                      std::string &err, TargetArch arch)
{
    return write(path, std::vector<BackendResult>{func}, extraUndefined, err, arch);
}

bool ElfWriter::write(const std::string &path, const std::vector<BackendResult> &funcs,
                      const std::vector<Symbol> &extraUndefined, std::string &err, TargetArch arch)
{
    if (funcs.empty())
    {
        err = "cannot write ELF object with no functions";
        return false;
    }

    if (arch == TargetArch::Arm32)
    {
        return writeElf32Arm(path, funcs, extraUndefined, err);
    }

    std::ofstream out(path, std::ios::binary);
    if (!out.is_open())
    {
        err = "could not open output: " + path;
        return false;
    }

    // ---- Build string tables ----
    Strtab shstrtab; // section names
    Strtab strtab;   // symbol names
    shstrtab.intern("");
    shstrtab.intern(".text");
    shstrtab.intern(".rela.text");
    shstrtab.intern(".rodata");
    shstrtab.intern(".symtab");
    shstrtab.intern(".strtab");
    shstrtab.intern(".shstrtab");
    shstrtab.intern(".note.GNU-stack");

    strtab.intern("");

    // ---- Build the symbol table ----
    // Order is important: the first non-null local symbols must
    // come first (SHN_UNDEF at index 0, then locals, then globals).
    // We track indices to use in relocations.
    std::vector<Elf64Sym> symbols;
    std::unordered_map<std::string, uint32_t> symIdx;

    // Index 0: the required UNDEF null symbol
    {
        Elf64Sym s{};
        s.st_info = stInfo(STB_LOCAL, STT_NOTYPE);
        s.st_shndx = SHN_UNDEF;
        symbols.push_back(s);
        symIdx[""] = 0;
    }

    // Add a FILE symbol for diagnostics (some linkers want it).
    {
        Elf64Sym s{};
        s.st_name = strtab.intern("trypillia_aot.c");
        s.st_info = stInfo(STB_LOCAL, STT_FILE);
        s.st_shndx = SHN_UNDEF;
        symbols.push_back(s);
    }

    // Add .text and .rodata section symbols (must be local).
    // These have STT_SECTION and point to the section index.
    // We don't know the final section index yet; we patch later.
    // For now, record the symbol-table position so we can fill
    // shndx once we know the layout.
    // Actually, this is a chicken-and-egg: section indices depend
    // on the order of section headers, which we determine after
    // building the data. We allocate two "placeholder" entries
    // here and patch st_shndx after layout.
    uint32_t textSectionSymIdx = static_cast<uint32_t>(symbols.size());
    {
        Elf64Sym s{};
        s.st_name = strtab.intern(".text");
        s.st_info = stInfo(STB_LOCAL, STT_SECTION);
        s.st_shndx = 0; // patched after layout
        symbols.push_back(s);
    }
    uint32_t rodataSectionSymIdx = static_cast<uint32_t>(symbols.size());
    {
        Elf64Sym s{};
        s.st_name = strtab.intern(".rodata");
        s.st_info = stInfo(STB_LOCAL, STT_SECTION);
        s.st_shndx = 0; // patched after layout
        symbols.push_back(s);
    }

    // Defer adding GLOBAL symbols until after all LOCAL symbols
    // are collected.  ELF requires all LOCAL symbols to precede
    // all GLOBAL symbols in .symtab.

    // Collect rodata LOCAL symbols first (they depend on section
    // layout, but we know idx_rodata already).
    // ---- Build sections in their file order ----
    // Layout:
    //   [ELF header]
    //   [.text data]
    //   [.rela.text data]
    //   [.rodata data]
    //   [.symtab data]
    //   [.strtab data]
    //   [.shstrtab data]
    //   [section headers]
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

    std::vector<uint8_t> rodataData;
    std::vector<std::pair<std::string, uint64_t>> rodataSymbols;
    std::unordered_map<std::string, uint64_t> rodataSeen;
    for (const auto &fn : funcs)
    {
        for (const auto &rod : fn.rodata)
        {
            if (rodataSeen.count(rod.symbol))
                continue;
            uint64_t rodOff = rodataData.size();
            rodataSeen[rod.symbol] = rodOff;
            rodataSymbols.push_back({rod.symbol, rodOff});
            rodataData.insert(rodataData.end(), rod.data.begin(), rod.data.end());
            if (rodataData.size() % 8)
            {
                size_t pad = 8 - (rodataData.size() % 8);
                rodataData.insert(rodataData.end(), pad, 0);
            }
        }
    }

    // We need to know section indices to patch symbols; let's
    // decide the order up front:
    //   0: SHN_UNDEF
    //   1: .text
    //   2: .rela.text
    //   3: .rodata
    //   4: .symtab
    //   5: .strtab
    //   6: .shstrtab
    const int idx_NULL = 0;
    const int idx_text = 1;
    const int idx_rela = 2;
    const int idx_rodata = 3;
    const int idx_symtab = 4;
    const int idx_strtab = 5;
    const int idx_shstrtab = 6;
    const int total_sections = 8;

    // Patch the section-symbols' shndx.
    {
        Elf64Sym &st = symbols[textSectionSymIdx];
        st.st_shndx = static_cast<uint16_t>(idx_text);
    }
    {
        Elf64Sym &st = symbols[rodataSectionSymIdx];
        st.st_shndx = static_cast<uint16_t>(idx_rodata);
    }

    // Add rodata local symbols for string constants (LOCAL, before GLOBALs).
    for (const auto &rs : rodataSymbols)
    {
        Elf64Sym s{};
        s.st_name = strtab.intern(rs.first);
        s.st_info = stInfo(STB_LOCAL, STT_OBJECT);
        s.st_shndx = static_cast<uint16_t>(idx_rodata);
        s.st_value = rs.second;
        s.st_size = 0;
        symbols.push_back(s);
        symIdx[rs.first] = static_cast<uint32_t>(symbols.size()) - 1;
    }

    // ---- Now add GLOBAL symbols ----

    // Public symbol for every AOT-compiled function in this object.
    for (size_t k = 0; k < funcs.size(); ++k)
    {
        const auto &fn = funcs[k];
        if (symIdx.count(fn.entrySymbol))
        {
            err = "duplicate function symbol in ELF object: " + fn.entrySymbol;
            return false;
        }
        Elf64Sym s{};
        s.st_name = strtab.intern(fn.entrySymbol);
        s.st_info = stInfo(STB_GLOBAL, STT_FUNC);
        s.st_shndx = static_cast<uint16_t>(idx_text);
        s.st_value = funcOffsets[k];
        s.st_size = static_cast<uint64_t>(fn.code.size());
        symbols.push_back(s);
        symIdx[fn.entrySymbol] = static_cast<uint32_t>(symbols.size()) - 1;
    }

    // Undefined symbols (aot_*_helper, jit_*_helper, etc.)
    // The caller (X64ObjectBackend / AOTModule) gives us a list of
    // helper symbols that the code references. We add them as
    // STB_GLOBAL STT_NOTYPE SHN_UNDEF, skipping any symbol already
    // defined in this object file.
    for (const auto &us : extraUndefined)
    {
        if (symIdx.count(us.name))
            continue;
        Elf64Sym s{};
        s.st_name = strtab.intern(us.name);
        s.st_info = stInfo(STB_GLOBAL, STT_NOTYPE);
        s.st_shndx = SHN_UNDEF;
        symbols.push_back(s);
        symIdx[us.name] = static_cast<uint32_t>(symbols.size()) - 1;
    }

    // Build relocations across all functions (must happen after symIdx is finalized).
    std::vector<Elf64Rela> relaText;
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
            Elf64Rela er{};
            er.r_offset = funcOffsets[k] + r.offset;
            er.r_info = rInfo(it->second, static_cast<uint32_t>(r.kind));
            er.r_addend = r.addend;
            relaText.push_back(er);
        }
    }

    // Build .symtab data
    std::vector<uint8_t> symtabData;
    for (const auto &s : symbols)
    {
        size_t pos = symtabData.size();
        symtabData.resize(pos + sizeof(Elf64Sym));
        std::memcpy(&symtabData[pos], &s, sizeof(Elf64Sym));
    }
    // Build .rela.text data
    std::vector<uint8_t> relaData;
    for (const auto &r : relaText)
    {
        size_t pos = relaData.size();
        relaData.resize(pos + sizeof(Elf64Rela));
        std::memcpy(&relaData[pos], &r, sizeof(Elf64Rela));
    }

    // ---- Layout ----
    uint64_t off = 0;
    Elf64Ehdr ehdr{};
    std::memset(&ehdr, 0, sizeof(ehdr));
    ehdr.e_ident[0] = 0x7f;
    ehdr.e_ident[1] = 'E';
    ehdr.e_ident[2] = 'L';
    ehdr.e_ident[3] = 'F';
    ehdr.e_ident[4] = ELFCLASS64;
    ehdr.e_ident[5] = ELFDATA2LSB;
    ehdr.e_ident[6] = EV_CURRENT;
    ehdr.e_ident[7] = ELFOSABI_NONE;
    ehdr.e_type = ET_REL;
    ehdr.e_machine = (arch == TargetArch::AArch64) ? EM_AARCH64 : EM_X86_64;
    ehdr.e_version = EV;
    ehdr.e_ehsize = sizeof(Elf64Ehdr);
    ehdr.e_shentsize = sizeof(Elf64Shdr);
    ehdr.e_phentsize = 0; // no program headers for ET_REL
    ehdr.e_shnum = total_sections;
    ehdr.e_shstrndx = idx_shstrtab;

    // Section header offsets
    off = sizeof(Elf64Ehdr);
    uint64_t off_text = off;
    off += textData.size();
    if (off % 8)
        off += 8 - (off % 8);
    uint64_t off_rela = off;
    off += relaData.size();
    if (off % 8)
        off += 8 - (off % 8);
    uint64_t off_rodata = off;
    off += rodataData.size();
    if (off % 8)
        off += 8 - (off % 8);
    uint64_t off_symtab = off;
    off += symtabData.size();
    if (off % 8)
        off += 8 - (off % 8);
    uint64_t off_strtab = off;
    off += strtab.bytes.size();
    if (off % 8)
        off += 8 - (off % 8);
    uint64_t off_shstrtab = off;
    off += shstrtab.bytes.size();
    if (off % 8)
        off += 8 - (off % 8);
    uint64_t off_shdrs = off;

    // ---- Write ELF header ----
    ehdr.e_shoff = off_shdrs;
    writeEhdr(out, ehdr);

    // ---- Write section data ----
    out.write(reinterpret_cast<const char *>(textData.data()), textData.size());
    if (textData.size() % 8)
    {
        uint8_t pad[8] = {0};
        out.write(reinterpret_cast<const char *>(pad), 8 - (textData.size() % 8));
    }
    out.write(reinterpret_cast<const char *>(relaData.data()), relaData.size());
    if (relaData.size() % 8)
    {
        uint8_t pad[8] = {0};
        out.write(reinterpret_cast<const char *>(pad), 8 - (relaData.size() % 8));
    }
    out.write(reinterpret_cast<const char *>(rodataData.data()), rodataData.size());
    if (rodataData.size() % 8)
    {
        uint8_t pad[8] = {0};
        out.write(reinterpret_cast<const char *>(pad), 8 - (rodataData.size() % 8));
    }
    out.write(reinterpret_cast<const char *>(symtabData.data()), symtabData.size());
    if (symtabData.size() % 8)
    {
        uint8_t pad[8] = {0};
        out.write(reinterpret_cast<const char *>(pad), 8 - (symtabData.size() % 8));
    }
    out.write(reinterpret_cast<const char *>(strtab.bytes.data()), strtab.bytes.size());
    if (strtab.bytes.size() % 8)
    {
        uint8_t pad[8] = {0};
        out.write(reinterpret_cast<const char *>(pad), 8 - (strtab.bytes.size() % 8));
    }
    out.write(reinterpret_cast<const char *>(shstrtab.bytes.data()), shstrtab.bytes.size());
    if (shstrtab.bytes.size() % 8)
    {
        uint8_t pad[8] = {0};
        out.write(reinterpret_cast<const char *>(pad), 8 - (shstrtab.bytes.size() % 8));
    }

    // ---- Write section headers ----
    Elf64Shdr shdr{};

    // SHT_NULL
    shdr = {};
    shdr.sh_name = 0;
    shdr.sh_type = SHT_NULL;
    writeShdr(out, shdr);

    // .text
    shdr = {};
    shdr.sh_name = shstrtab.intern(".text");
    shdr.sh_type = SHT_PROGBITS;
    shdr.sh_flags = SHF_ALLOC | SHF_EXECINSTR;
    shdr.sh_offset = off_text;
    shdr.sh_size = textData.size();
    shdr.sh_addralign = 16;
    writeShdr(out, shdr);

    // .rela.text
    shdr = {};
    shdr.sh_name = shstrtab.intern(".rela.text");
    shdr.sh_type = SHT_RELA;
    shdr.sh_offset = off_rela;
    shdr.sh_size = relaData.size();
    shdr.sh_link = idx_symtab;
    shdr.sh_info = idx_text;
    shdr.sh_addralign = 8;
    shdr.sh_entsize = sizeof(Elf64Rela);
    writeShdr(out, shdr);

    // .rodata
    shdr = {};
    shdr.sh_name = shstrtab.intern(".rodata");
    shdr.sh_type = SHT_PROGBITS;
    shdr.sh_flags = SHF_ALLOC;
    shdr.sh_offset = off_rodata;
    shdr.sh_size = rodataData.size();
    shdr.sh_addralign = 1;
    writeShdr(out, shdr);

    // .symtab
    shdr = {};
    shdr.sh_name = shstrtab.intern(".symtab");
    shdr.sh_type = SHT_SYMTAB;
    shdr.sh_offset = off_symtab;
    shdr.sh_size = symtabData.size();
    shdr.sh_link = idx_strtab;
    // sh_info = index of first non-local (GLOBAL) symbol.
    // Compute dynamically: count symbols with LOCAL binding.
    {
        uint32_t firstGlobal = 0;
        for (const auto &sym : symbols)
        {
            if ((sym.st_info >> 4) == STB_LOCAL)
                firstGlobal++;
            else
                break;
        }
        shdr.sh_info = firstGlobal;
    }
    shdr.sh_addralign = 8;
    shdr.sh_entsize = sizeof(Elf64Sym);
    writeShdr(out, shdr);

    // .strtab
    shdr = {};
    shdr.sh_name = shstrtab.intern(".strtab");
    shdr.sh_type = SHT_STRTAB;
    shdr.sh_offset = off_strtab;
    shdr.sh_size = strtab.bytes.size();
    shdr.sh_addralign = 1;
    writeShdr(out, shdr);

    // .shstrtab
    shdr = {};
    shdr.sh_name = shstrtab.intern(".shstrtab");
    shdr.sh_type = SHT_STRTAB;
    shdr.sh_offset = off_shstrtab;
    shdr.sh_size = shstrtab.bytes.size();
    shdr.sh_addralign = 1;
    writeShdr(out, shdr);

    // .note.GNU-stack (empty, no flags). Its presence tells the linker
    // that this object does not require an executable stack, avoiding
    // the "missing .note.GNU-stack section implies executable stack"
    // warning and the resulting W^X regression.
    shdr = {};
    shdr.sh_name = shstrtab.intern(".note.GNU-stack");
    shdr.sh_type = SHT_PROGBITS;
    shdr.sh_flags = 0;
    shdr.sh_offset = off_shdrs;
    shdr.sh_size = 0;
    shdr.sh_addralign = 1;
    writeShdr(out, shdr);

    out.close();
    return true;
}

} // namespace trypillia::aot::object
