// A small PNG reader for the portrait tool: the chunks, zlib's inflate (stored, fixed and dynamic Huffman blocks) and
// the scanline filters, written out here so the build needs no image library.
#include "png_read.h"

#include <stdio.h>
#include <string.h>

namespace portrait {

namespace {

uint32_t Read32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

// --- Inflate (RFC 1951)

class BitReader {
public:
    BitReader(const std::vector<uint8_t>& data, size_t start) : bytes(data), position(start) {}

    // The next `count` bits, least significant first; -1 past the end.
    int Bits(int count)
    {
        int value = 0;
        for (int i = 0; i < count; i++) {
            if (position >= bytes.size())
                return -1;
            int bit = (bytes[position] >> bitInByte) & 1;
            value |= bit << i;
            if (++bitInByte == 8) {
                bitInByte = 0;
                position++;
            }
        }
        return value;
    }

    void AlignToByte()
    {
        if (bitInByte != 0) {
            bitInByte = 0;
            position++;
        }
    }

    size_t Position() const
    {
        return position;
    }

    void Skip(size_t count)
    {
        position += count;
    }

private:
    const std::vector<uint8_t>& bytes;
    size_t position;
    int bitInByte = 0;
};

// A canonical Huffman code: the count of codes of each length and the symbols in code order.
struct Huffman {
    int counts[16] = {};
    std::vector<int> symbols;
};

void BuildHuffman(Huffman& code, const int* lengths, int count)
{
    memset(code.counts, 0, sizeof(code.counts));
    for (int i = 0; i < count; i++)
        code.counts[lengths[i]]++;
    code.counts[0] = 0;
    int offsets[16] = {};
    for (int length = 1; length < 16; length++)
        offsets[length] = offsets[length - 1] + code.counts[length - 1];
    code.symbols.assign(static_cast<size_t>(count), 0);
    for (int i = 0; i < count; i++) {
        if (lengths[i] != 0)
            code.symbols[static_cast<size_t>(offsets[lengths[i]]++)] = i;
    }
}

// Decodes one symbol; -1 on bad data.
int Decode(BitReader& reader, const Huffman& code)
{
    int value = 0;
    int first = 0;
    int index = 0;
    for (int length = 1; length < 16; length++) {
        int bit = reader.Bits(1);
        if (bit < 0)
            return -1;
        value |= bit;
        int count = code.counts[length];
        if (value - first < count)
            return code.symbols[static_cast<size_t>(index + value - first)];
        index += count;
        first = (first + count) << 1;
        value <<= 1;
    }
    return -1;
}

constexpr int LENGTH_BASE[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr int LENGTH_EXTRA[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                  2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr int DISTANCE_BASE[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                   193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385,
                                   24577};
constexpr int DISTANCE_EXTRA[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
                                    6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

bool InflateBlock(BitReader& reader, std::vector<uint8_t>& out, const Huffman& literals, const Huffman& distances)
{
    for (;;) {
        int symbol = Decode(reader, literals);
        if (symbol < 0)
            return false;
        if (symbol < 256) {
            out.push_back(static_cast<uint8_t>(symbol));
            continue;
        }
        if (symbol == 256)
            return true;
        symbol -= 257;
        if (symbol >= 29)
            return false;
        int length = LENGTH_BASE[symbol] + reader.Bits(LENGTH_EXTRA[symbol]);
        int distanceSymbol = Decode(reader, distances);
        if (distanceSymbol < 0 || distanceSymbol >= 30)
            return false;
        int extra = reader.Bits(DISTANCE_EXTRA[distanceSymbol]);
        size_t distance = static_cast<size_t>(DISTANCE_BASE[distanceSymbol] + extra);
        if (distance > out.size())
            return false;
        for (int i = 0; i < length; i++)
            out.push_back(out[out.size() - distance]);
    }
}

bool Inflate(const std::vector<uint8_t>& data, std::vector<uint8_t>& out, std::string& error)
{
    if (data.size() < 2 || (data[0] & 0x0F) != 8) {
        error = "not zlib deflate data";
        return false;
    }
    BitReader reader(data, 2);
    for (;;) {
        int last = reader.Bits(1);
        int type = reader.Bits(2);
        if (last < 0 || type < 0) {
            error = "truncated image data";
            return false;
        }
        if (type == 0) {
            reader.AlignToByte();
            size_t at = reader.Position();
            if (at + 4 > data.size()) {
                error = "truncated stored block";
                return false;
            }
            size_t length = data[at] | (data[at + 1] << 8);
            if (at + 4 + length > data.size()) {
                error = "truncated stored block";
                return false;
            }
            const uint8_t* block = data.data() + at + 4;
            out.insert(out.end(), block, block + length);
            reader.Skip(4 + length);
        } else if (type == 1) {
            int lengths[320];
            for (int i = 0; i < 288; i++)
                lengths[i] = i < 144 ? 8 : (i < 256 ? 9 : (i < 280 ? 7 : 8));
            Huffman literals;
            BuildHuffman(literals, lengths, 288);
            for (int i = 0; i < 30; i++)
                lengths[i] = 5;
            Huffman distances;
            BuildHuffman(distances, lengths, 30);
            if (!InflateBlock(reader, out, literals, distances)) {
                error = "bad fixed Huffman block";
                return false;
            }
        } else if (type == 2) {
            int literalCount = reader.Bits(5) + 257;
            int distanceCount = reader.Bits(5) + 1;
            int codeCount = reader.Bits(4) + 4;
            constexpr int ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            int codeLengths[19] = {};
            for (int i = 0; i < codeCount; i++)
                codeLengths[ORDER[i]] = reader.Bits(3);
            Huffman lengthCode;
            BuildHuffman(lengthCode, codeLengths, 19);
            int lengths[320] = {};
            int filled = 0;
            while (filled < literalCount + distanceCount) {
                int symbol = Decode(reader, lengthCode);
                if (symbol < 0) {
                    error = "bad code lengths";
                    return false;
                }
                if (symbol < 16) {
                    lengths[filled++] = symbol;
                    continue;
                }
                int repeat = 0;
                int value = 0;
                if (symbol == 16) {
                    if (filled == 0) {
                        error = "bad code lengths";
                        return false;
                    }
                    value = lengths[filled - 1];
                    repeat = 3 + reader.Bits(2);
                } else if (symbol == 17) {
                    repeat = 3 + reader.Bits(3);
                } else {
                    repeat = 11 + reader.Bits(7);
                }
                if (filled + repeat > literalCount + distanceCount) {
                    error = "bad code lengths";
                    return false;
                }
                for (int i = 0; i < repeat; i++)
                    lengths[filled++] = value;
            }
            Huffman literals;
            BuildHuffman(literals, lengths, literalCount);
            Huffman distances;
            BuildHuffman(distances, lengths + literalCount, distanceCount);
            if (!InflateBlock(reader, out, literals, distances)) {
                error = "bad dynamic Huffman block";
                return false;
            }
        } else {
            error = "bad block type";
            return false;
        }
        if (last == 1)
            return true;
    }
}

// --- Scanlines

uint8_t Paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc)
        return static_cast<uint8_t>(a);
    return static_cast<uint8_t>(pb <= pc ? b : c);
}

bool Unfilter(std::vector<uint8_t>& data, int height, size_t rowBytes, int pixelBytes, std::string& error)
{
    if (data.size() < static_cast<size_t>(height) * (rowBytes + 1)) {
        error = "image data too short";
        return false;
    }
    std::vector<uint8_t> previous(rowBytes, 0);
    for (int y = 0; y < height; y++) {
        uint8_t* row = &data[static_cast<size_t>(y) * (rowBytes + 1)];
        int filter = row[0];
        uint8_t* line = row + 1;
        for (size_t i = 0; i < rowBytes; i++) {
            int left = i >= static_cast<size_t>(pixelBytes) ? line[i - pixelBytes] : 0;
            int up = previous[i];
            int upLeft = i >= static_cast<size_t>(pixelBytes) ? previous[i - pixelBytes] : 0;
            switch (filter) {
            case 0:
                break;
            case 1:
                line[i] = static_cast<uint8_t>(line[i] + left);
                break;
            case 2:
                line[i] = static_cast<uint8_t>(line[i] + up);
                break;
            case 3:
                line[i] = static_cast<uint8_t>(line[i] + (left + up) / 2);
                break;
            case 4:
                line[i] = static_cast<uint8_t>(line[i] + Paeth(left, up, upLeft));
                break;
            default:
                error = "bad scanline filter";
                return false;
            }
        }
        memcpy(previous.data(), line, rowBytes);
    }
    return true;
}

} // namespace

bool ReadPng(const char* path, RgbaImage& image, std::string& error)
{
    FILE* file = fopen(path, "rb");
    if (file == nullptr) {
        error = "cannot open";
        return false;
    }
    std::vector<uint8_t> bytes;
    uint8_t chunk[65536];
    size_t got = 0;
    while ((got = fread(chunk, 1, sizeof(chunk), file)) > 0)
        bytes.insert(bytes.end(), chunk, chunk + got);
    fclose(file);
    static const uint8_t SIGNATURE[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (bytes.size() < 8 || memcmp(bytes.data(), SIGNATURE, 8) != 0) {
        error = "not a PNG file";
        return false;
    }
    int width = 0;
    int height = 0;
    int depth = 0;
    int colourType = 0;
    std::vector<uint8_t> palette;
    std::vector<uint8_t> paletteAlpha;
    std::vector<uint8_t> compressed;
    size_t at = 8;
    while (at + 8 <= bytes.size()) {
        uint32_t length = Read32(&bytes[at]);
        const char* type = reinterpret_cast<const char*>(&bytes[at + 4]);
        const uint8_t* body = &bytes[at + 8];
        if (at + 12 + length > bytes.size()) {
            error = "truncated chunk";
            return false;
        }
        if (memcmp(type, "IHDR", 4) == 0) {
            width = static_cast<int>(Read32(body));
            height = static_cast<int>(Read32(body + 4));
            depth = body[8];
            colourType = body[9];
            if (body[12] != 0) {
                error = "interlaced PNGs are not supported (save it without interlacing)";
                return false;
            }
        } else if (memcmp(type, "PLTE", 4) == 0) {
            palette.assign(body, body + length);
        } else if (memcmp(type, "tRNS", 4) == 0) {
            paletteAlpha.assign(body, body + length);
        } else if (memcmp(type, "IDAT", 4) == 0) {
            compressed.insert(compressed.end(), body, body + length);
        } else if (memcmp(type, "IEND", 4) == 0) {
            break;
        }
        at += 12 + length;
    }
    int channels = colourType == 0 ? 1 : colourType == 2 ? 3 : colourType == 3 ? 1 : colourType == 4 ? 2 : 4;
    bool supportedDepth = depth == 8 || depth == 16 || (colourType == 3 && depth == 8);
    if (width <= 0 || height <= 0 || !supportedDepth || colourType == 1 || colourType > 6) {
        error = "unsupported PNG (use 8 or 16 bits per channel)";
        return false;
    }
    int sampleBytes = depth / 8;
    int pixelBytes = channels * sampleBytes;
    size_t rowBytes = static_cast<size_t>(width) * pixelBytes;
    std::vector<uint8_t> raw;
    if (!Inflate(compressed, raw, error) || !Unfilter(raw, height, rowBytes, pixelBytes, error))
        return false;
    image.width = width;
    image.height = height;
    image.hasAlpha = colourType == 4 || colourType == 6 || !paletteAlpha.empty();
    image.pixels.assign(static_cast<size_t>(width) * height * 4, 255);
    for (int y = 0; y < height; y++) {
        const uint8_t* line = &raw[static_cast<size_t>(y) * (rowBytes + 1) + 1];
        for (int x = 0; x < width; x++) {
            const uint8_t* p = line + static_cast<size_t>(x) * pixelBytes;
            uint8_t* o = &image.pixels[(static_cast<size_t>(y) * width + x) * 4];
            auto sample = [&](int channel) {
                return p[channel * sampleBytes];
            };
            if (colourType == 3) {
                size_t index = p[0];
                if (index * 3 + 2 < palette.size()) {
                    o[0] = palette[index * 3];
                    o[1] = palette[index * 3 + 1];
                    o[2] = palette[index * 3 + 2];
                }
                o[3] = index < paletteAlpha.size() ? paletteAlpha[index] : 255;
            } else if (channels <= 2) {
                o[0] = o[1] = o[2] = sample(0);
                o[3] = channels == 2 ? sample(1) : 255;
            } else {
                o[0] = sample(0);
                o[1] = sample(1);
                o[2] = sample(2);
                o[3] = channels == 4 ? sample(3) : 255;
            }
        }
    }
    return true;
}

} // namespace portrait
