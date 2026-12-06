#ifndef SERIALIZER_H
#define SERIALIZER_H

#include <cstddef>
#include <cstdint>
#include <istream>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include "../compiler/Chunk.h"

class Serializer
{
  public:
#ifndef TRYPILLIA_EMBEDDED
    static bool buildStandalone(ObjFunction *function, const std::string &trypilliaExePath,
                                const std::string &outputPath);
    static ObjFunction *loadEmbeddedBytecode(const std::string &currentExePath);
#endif
    static bool serializeToBuffer(ObjFunction *function, std::vector<uint8_t> &outBuffer);
    static ObjFunction *deserializeFromBuffer(const uint8_t *data, size_t size);

  private:
    static void writeFunction(std::ostream &out, ObjFunction *function);
    static ObjFunction *readFunction(std::istream &in);

    static void writeChunk(std::ostream &out, Chunk *chunk);
    static Chunk *readChunk(std::istream &in);

    static void writeValue(std::ostream &out, const VMValue &value);
    static VMValue readValue(std::istream &in);

    static void writeString(std::ostream &out, const std::string &str);
    static std::string readString(std::istream &in);
};

#endif
