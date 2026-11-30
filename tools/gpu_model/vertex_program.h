// ARB_vertex_program 1.0 for the host's GPU model (tools/gpu_model): parses a program's text and runs the part of it
// that the clip-space position depends on, one vertex at a time.
#pragma once

#include <stdint.h>

#include <string>
#include <vector>

namespace gpu_model {

// A vertex's inputs: position, normal, colour, texture coordinate sets 0-3 (as the program reads them).
constexpr int ATTRIBUTES = 7;
constexpr int ATTRIBUTE_POSITION = 0;
constexpr int ATTRIBUTE_NORMAL = 1;
constexpr int ATTRIBUTE_COLOR = 2;
constexpr int ATTRIBUTE_TEXCOORD = 3;

struct Vector4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};

class VertexProgram {
public:
    // False when the text uses what the model does not know (the error says what).
    bool Parse(const char* text, std::string& error);
    // Instructions in the program (what the GPU runs for every vertex).
    int Length() const;
    // The clip-space position of a vertex, with the program environment parameters `environment`.
    Vector4 Position(const Vector4* attributes, const Vector4* environment) const;

private:
    enum class File : uint8_t {
        TEMPORARY,
        ENVIRONMENT,
        CONSTANT,
        ATTRIBUTE,
        RESULT,
    };

    struct Source {
        File file = File::TEMPORARY;
        int index = 0;
        uint8_t swizzle[4] = {0, 1, 2, 3};
        bool negate = false;
    };

    struct Instruction {
        int opcode = 0;
        File file = File::TEMPORARY;
        int index = 0;
        uint8_t mask = 0xF;
        Source sources[3];
        int sourceCount = 0;
    };

    struct Symbol {
        std::string name;
        File file = File::TEMPORARY;
        int index = 0;
    };

    bool ParseDeclaration(const std::string& statement, std::string& error);
    bool ParseInstruction(const std::string& statement, std::string& error);
    bool ParseOperand(std::string text, bool destination, Source& source, uint8_t& mask, std::string& error);
    const Symbol* Find(const std::string& name) const;
    void KeepWhatThePositionNeeds();

    std::vector<Symbol> symbols;
    std::vector<Vector4> constants;
    std::vector<Instruction> instructions; // all of them
    std::vector<Instruction> positionCode; // those the position depends on
    int temporaries = 0;
};

} // namespace gpu_model
