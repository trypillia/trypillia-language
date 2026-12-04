#include "CoffWriter.h"

#include <cstring>
#include <fstream>
#include <unordered_map>

namespace trypillia::aot::object
{

// =============================================================
// PE/COFF x86-64 constants
// =============================================================

static constexpr uint16_t IMAGE_FILE_MACHINE_AMD64 = 0x8664u;
static constexpr uint16_t IMAGE_FILE_MACHINE_ARM64 = 0xAA64u;

static constexpr uint32_t IMAGE_SCN_CNT_CODE = 0x00000020u;
static constexpr uint32_t IMAGE_SCN_CNT_INITIALIZED_DATA = 0x00000040u;
static constexpr uint32_t IMAGE_SCN_ALIGN_8BYTES = 0x00400000u;
static constexpr uint32_t IMAGE_SCN_ALIGN_16BYTES = 0x00500000u;
static constexpr uint32_t IMAGE_SCN_MEM_EXECUTE = 0x20000000u;
static constexpr uint32_t IMAGE_SCN_MEM_READ = 0x40000000u;

static constexpr uint16_t IMAGE_REL_AMD64_ADDR64 = 0x0001u;
static constexpr uint16_t IMAGE_REL_AMD64_REL32 = 0x0004u;

static constexpr uint16_t IMAGE_REL_ARM64_BRANCH26 = 0x0003u;
static constexpr uint16_t IMAGE_REL_ARM64_PAGEBASE_REL21 = 0x0004u;
static constexpr uint16_t IMAGE_REL_ARM64_PAGEOFFSET_12A = 0x0006u;
static constexpr uint16_t IMAGE_REL_ARM64_ADDR64 = 0x000Eu;

static constexpr uint8_t IMAGE_SYM_CLASS_EXTERNAL = 2u;
static constexpr uint8_t IMAGE_SYM_CLASS_STATIC = 3u;

static constexpr uint16_t IMAGE_SYM_TYPE_FUNC = 0x0020u;

static void putU16(std::ofstream &out, uint16_t v)
{
    out.put(static_cast<char>(v & 0xffu));
    out.put(static_cast<char>((v >> 8) & 0xffu));
}

static void putU32(std::ofstream &out, uint32_t v)
{
    out.put(static_cast<char>(v & 0xffu));
    out.put(static_cast<char>((v >> 8) & 0xffu));
    out.put(static_cast<char>((v >> 16) & 0xffu));
    out.put(static_cast<char>((v >> 24) & 0xffu));
}

static void putName8(std::ofstream &out, const char *name)
{
    char buf[8] = {0};
    size_t len = std::strlen(name);
    if (len > 8)
        len = 8;
    std::memcpy(buf, name, len);
    out.write(buf, 8);
}

struct CoffStrtab
{
    // First 4 bytes of COFF string table are its total size (including the 4-byte header).
    std::vector<uint8_t> bytes;
    std::unordered_map<std::string, uint32_t> offsets;

    CoffStrtab()
    {
        bytes.resize(4, 0);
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

    void finalize()
    {
        uint32_t sz = static_cast<uint32_t>(bytes.size());
        bytes[0] = static_cast<uint8_t>(sz & 0xffu);
        bytes[1] = static_cast<uint8_t>((sz >> 8) & 0xffu);
        bytes[2] = static_cast<uint8_t>((sz >> 16) & 0xffu);
        bytes[3] = static_cast<uint8_t>((sz >> 24) & 0xffu);
    }
};

struct CoffSym
{
    std::string name;
    uint32_t value = 0;
    int16_t sectionNumber = 0; // 0 = UNDEF, 1 = .text, 2 = .rdata
    uint16_t type = 0;
    uint8_t storageClass = IMAGE_SYM_CLASS_EXTERNAL;
    uint8_t numAuxSymbols = 0;
};

struct CoffReloc
{
    uint32_t virtualAddress = 0;
    uint32_t symbolTableIndex = 0;
    uint16_t type = 0;
};

bool CoffWriter::write(const std::string &path, const x64::BackendResult &func,
                       const std::vector<Symbol> &extraUndefined, std::string &err, TargetArch arch)
{
    return write(path, std::vector<x64::BackendResult>{func}, extraUndefined, err, arch);
}

bool CoffWriter::write(const std::string &path, const std::vector<x64::BackendResult> &funcs,
                       const std::vector<Symbol> &extraUndefined, std::string &err, TargetArch arch)
{
    if (funcs.empty())
    {
        err = "cannot write COFF object with no functions";
        return false;
    }

    std::ofstream out(path, std::ios::binary);
    if (!out.is_open())
    {
        err = "could not open output: " + path;
        return false;
    }

    // ---- Assemble .text and .rdata ----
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

    std::vector<uint8_t> rdataData;
    std::vector<std::pair<std::string, uint32_t>> rdataSymbols;
    std::unordered_map<std::string, uint32_t> rdataSeen;
    for (const auto &fn : funcs)
    {
        for (const auto &rod : fn.rodata)
        {
            if (rdataSeen.count(rod.symbol))
                continue;
            uint32_t rodOff = static_cast<uint32_t>(rdataData.size());
            rdataSeen[rod.symbol] = rodOff;
            rdataSymbols.push_back({rod.symbol, rodOff});
            rdataData.insert(rdataData.end(), rod.data.begin(), rod.data.end());
            if (rdataData.size() % 8)
            {
                size_t pad = 8 - (rdataData.size() % 8);
                rdataData.insert(rdataData.end(), pad, 0);
            }
        }
    }

    bool hasRdata = !rdataData.empty();
    uint16_t numSections = hasRdata ? 2u : 1u;

    // ---- Build COFF symbol table ----
    std::vector<CoffSym> symbols;
    std::unordered_map<std::string, uint32_t> symIdx;

    // 1. Local .rdata symbols (section 2)
    for (const auto &rs : rdataSymbols)
    {
        CoffSym s;
        s.name = rs.first;
        s.value = rs.second;
        s.sectionNumber = 2;
        s.type = 0;
        s.storageClass = IMAGE_SYM_CLASS_STATIC;
        symIdx[rs.first] = static_cast<uint32_t>(symbols.size());
        symbols.push_back(std::move(s));
    }

    // 2. Global defined function symbols (section 1: .text)
    for (size_t k = 0; k < funcs.size(); ++k)
    {
        const auto &fn = funcs[k];
        if (symIdx.count(fn.entrySymbol))
        {
            err = "duplicate function symbol in COFF object: " + fn.entrySymbol;
            return false;
        }
        CoffSym s;
        s.name = fn.entrySymbol;
        s.value = static_cast<uint32_t>(funcOffsets[k]);
        s.sectionNumber = 1;
        s.type = IMAGE_SYM_TYPE_FUNC;
        s.storageClass = IMAGE_SYM_CLASS_EXTERNAL;
        symIdx[fn.entrySymbol] = static_cast<uint32_t>(symbols.size());
        symbols.push_back(std::move(s));
    }

    // 3. Undefined external symbols (helpers in trypillia_rt / trypillia_core)
    for (const auto &us : extraUndefined)
    {
        if (symIdx.count(us.name))
            continue;
        CoffSym s;
        s.name = us.name;
        s.value = 0;
        s.sectionNumber = 0; // IMAGE_SYM_UNDEFINED
        s.type = 0;
        s.storageClass = IMAGE_SYM_CLASS_EXTERNAL;
        symIdx[us.name] = static_cast<uint32_t>(symbols.size());
        symbols.push_back(std::move(s));
    }

    // ---- Build .text relocations and apply in-place COFF addends ----
    std::vector<CoffReloc> textRelocs;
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
            CoffReloc cr;
            cr.virtualAddress = static_cast<uint32_t>(loc);
            cr.symbolTableIndex = it->second;

            if (r.kind == x64::RelocKind::R_X86_64_PC32)
            {
                if (loc + 4 > textData.size())
                {
                    err = "REL32 relocation out of bounds in COFF .text";
                    return false;
                }
                // COFF IMAGE_REL_AMD64_REL32 computes: *(int32_t*)loc += sym - (loc + 4).
                int32_t implicitAddend = static_cast<int32_t>(r.addend + 4);
                std::memcpy(&textData[loc], &implicitAddend, sizeof(int32_t));
                cr.type = IMAGE_REL_AMD64_REL32;
            }
            else if (r.kind == x64::RelocKind::R_X86_64_64 || r.kind == x64::RelocKind::R_AARCH64_ABS64)
            {
                if (loc + 8 > textData.size())
                {
                    err = "ADDR64 relocation out of bounds in COFF .text";
                    return false;
                }
                int64_t implicitAddend = r.addend;
                std::memcpy(&textData[loc], &implicitAddend, sizeof(int64_t));
                cr.type = (arch == TargetArch::AArch64) ? IMAGE_REL_ARM64_ADDR64 : IMAGE_REL_AMD64_ADDR64;
            }
            else if (r.kind == x64::RelocKind::R_AARCH64_CALL26)
            {
                if (loc + 4 > textData.size())
                {
                    err = "BRANCH26 relocation out of bounds in COFF .text";
                    return false;
                }
                cr.type = IMAGE_REL_ARM64_BRANCH26;
            }
            else if (r.kind == x64::RelocKind::R_AARCH64_ADR_PREL_PG_HI21)
            {
                if (loc + 4 > textData.size())
                {
                    err = "PAGEBASE_REL21 relocation out of bounds in COFF .text";
                    return false;
                }
                cr.type = IMAGE_REL_ARM64_PAGEBASE_REL21;
            }
            else if (r.kind == x64::RelocKind::R_AARCH64_ADD_ABS_LO12_NC)
            {
                if (loc + 4 > textData.size())
                {
                    err = "PAGEOFFSET_12A relocation out of bounds in COFF .text";
                    return false;
                }
                cr.type = IMAGE_REL_ARM64_PAGEOFFSET_12A;
            }
            else
            {
                err = "unsupported relocation kind for COFF";
                return false;
            }
            textRelocs.push_back(cr);
        }
    }

    if (textRelocs.size() > 0xffffu)
    {
        err = "too many relocations in COFF .text section (>65535)";
        return false;
    }

    // ---- Layout offsets ----
    // COFF Header (20) + numSections * SectionHeader (40)
    uint32_t textDataOff = 20u + static_cast<uint32_t>(numSections) * 40u;
    uint32_t textRelocOff = textDataOff + static_cast<uint32_t>(textData.size());
    uint32_t rdataDataOff = textRelocOff + static_cast<uint32_t>(textRelocs.size()) * 10u;
    uint32_t symtabOff = rdataDataOff + (hasRdata ? static_cast<uint32_t>(rdataData.size()) : 0u);

    // ---- Write COFF File Header (20 bytes) ----
    putU16(out, (arch == TargetArch::AArch64) ? IMAGE_FILE_MACHINE_ARM64 : IMAGE_FILE_MACHINE_AMD64);
    putU16(out, numSections);
    putU32(out, 0u); // TimeDateStamp
    putU32(out, symtabOff);
    putU32(out, static_cast<uint32_t>(symbols.size()));
    putU16(out, 0u); // SizeOfOptionalHeader
    putU16(out, 0u); // Characteristics

    // ---- Write Section Header 1: .text (40 bytes) ----
    putName8(out, ".text");
    putU32(out, 0u); // VirtualSize
    putU32(out, 0u); // VirtualAddress
    putU32(out, static_cast<uint32_t>(textData.size()));
    putU32(out, textDataOff);
    putU32(out, textRelocs.empty() ? 0u : textRelocOff);
    putU32(out, 0u); // PointerToLinenumbers
    putU16(out, static_cast<uint16_t>(textRelocs.size()));
    putU16(out, 0u); // NumberOfLinenumbers
    putU32(out, IMAGE_SCN_CNT_CODE | IMAGE_SCN_ALIGN_16BYTES | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ);

    // ---- Write Section Header 2: .rdata (40 bytes) ----
    if (hasRdata)
    {
        putName8(out, ".rdata");
        putU32(out, 0u);
        putU32(out, 0u);
        putU32(out, static_cast<uint32_t>(rdataData.size()));
        putU32(out, rdataDataOff);
        putU32(out, 0u);
        putU32(out, 0u);
        putU16(out, 0u);
        putU16(out, 0u);
        putU32(out, IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_ALIGN_8BYTES | IMAGE_SCN_MEM_READ);
    }

    // ---- Write .text data and relocations ----
    if (!textData.empty())
    {
        out.write(reinterpret_cast<const char *>(textData.data()), static_cast<std::streamsize>(textData.size()));
    }
    for (const auto &cr : textRelocs)
    {
        putU32(out, cr.virtualAddress);
        putU32(out, cr.symbolTableIndex);
        putU16(out, cr.type);
    }

    // ---- Write .rdata data ----
    if (hasRdata)
    {
        out.write(reinterpret_cast<const char *>(rdataData.data()), static_cast<std::streamsize>(rdataData.size()));
    }

    // ---- Write Symbol Table (18 bytes per entry) & build String Table ----
    CoffStrtab strtab;
    for (const auto &s : symbols)
    {
        if (s.name.size() <= 8)
        {
            putName8(out, s.name.c_str());
        }
        else
        {
            putU32(out, 0u);
            putU32(out, strtab.intern(s.name));
        }
        putU32(out, s.value);
        putU16(out, static_cast<uint16_t>(s.sectionNumber));
        putU16(out, s.type);
        out.put(static_cast<char>(s.storageClass));
        out.put(static_cast<char>(s.numAuxSymbols));
    }

    // ---- Write String Table ----
    strtab.finalize();
    out.write(reinterpret_cast<const char *>(strtab.bytes.data()), static_cast<std::streamsize>(strtab.bytes.size()));

    out.close();
    return true;
}

} // namespace trypillia::aot::object
