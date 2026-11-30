// ARB_vertex_program 1.0 for the host's GPU model (vertex_program.h). The subset the game's programs use: PARAM
// (environment parameters, arrays of them, constant vectors), TEMP, and the instructions with swizzles, masks and
// negation. Results other than the position are parsed and dropped.
#include "vertex_program.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>

namespace gpu_model {

namespace {

// The opcodes, in OPCODE_NAMES' order, with how many sources each takes.
enum Opcode {
    ABS, ADD, DP3, DP4, DPH, DST, EX2, EXP, FLR, FRC, LG2, LIT, LOG, MAD, MAX, MIN, MOV, MUL, POW, RCP, RSQ, SGE, SLT,
    SUB, XPD, OPCODE_COUNT,
};
constexpr const char* OPCODE_NAMES[OPCODE_COUNT] = {"ABS", "ADD", "DP3", "DP4", "DPH", "DST", "EX2", "EXP", "FLR",
                                                    "FRC", "LG2", "LIT", "LOG", "MAD", "MAX", "MIN", "MOV", "MUL",
                                                    "POW", "RCP", "RSQ", "SGE", "SLT", "SUB", "XPD"};
constexpr int OPCODE_SOURCES[OPCODE_COUNT] = {1, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 3, 2, 2, 1, 2, 2, 1, 1, 2, 2,
                                              2, 2};

constexpr int RESULT_POSITION = 0;
constexpr int MAX_TEMPORARIES = 32;

std::string Trim(const std::string& text)
{
    size_t first = 0;
    while (first < text.size() && isspace(static_cast<unsigned char>(text[first])))
        first++;
    size_t last = text.size();
    while (last > first && isspace(static_cast<unsigned char>(text[last - 1])))
        last--;
    return text.substr(first, last - first);
}

bool StartsWith(const std::string& text, const char* prefix)
{
    return text.compare(0, strlen(prefix), prefix) == 0;
}

// The statements between the header and END, split at semicolons, comments removed.
std::vector<std::string> Statements(const char* text)
{
    std::string body;
    for (const char* c = text; *c != '\0'; c++) {
        if (*c == '#') {
            while (*c != '\0' && *c != '\n')
                c++;
            if (*c == '\0')
                break;
        }
        body += *c;
    }
    std::vector<std::string> statements;
    size_t start = body.find('\n');
    while (start != std::string::npos && start < body.size()) {
        size_t end = body.find(';', start);
        if (end == std::string::npos)
            break;
        statements.push_back(Trim(body.substr(start, end - start)));
        start = end + 1;
    }
    return statements;
}

// Component number of x, y, z or w; -1 for anything else.
int Component(char c)
{
    const char* found = strchr("xyzw", c);
    return found != nullptr && c != '\0' ? static_cast<int>(found - "xyzw") : -1;
}

float Get(const Vector4& v, int component)
{
    const float values[4] = {v.x, v.y, v.z, v.w};
    return values[component];
}

void Set(Vector4& v, int component, float value)
{
    float* values[4] = {&v.x, &v.y, &v.z, &v.w};
    *values[component] = value;
}

} // namespace

const VertexProgram::Symbol* VertexProgram::Find(const std::string& name) const
{
    for (const Symbol& symbol : symbols) {
        if (symbol.name == name)
            return &symbol;
    }
    return nullptr;
}

// PARAM name = program.env[N]; PARAM name[n] = { program.env[A..B] }; PARAM name = { a, b, c, d }; TEMP a, b, c.
bool VertexProgram::ParseDeclaration(const std::string& statement, std::string& error)
{
    if (StartsWith(statement, "TEMP")) {
        std::string names = statement.substr(4);
        size_t start = 0;
        while (start <= names.size()) {
            size_t comma = names.find(',', start);
            size_t length = comma == std::string::npos ? std::string::npos : comma - start;
            std::string name = Trim(names.substr(start, length));
            if (!name.empty())
                symbols.push_back({name, File::TEMPORARY, temporaries++});
            if (comma == std::string::npos)
                break;
            start = comma + 1;
        }
        if (temporaries > MAX_TEMPORARIES) {
            error = "too many temporaries";
            return false;
        }
        return true;
    }
    size_t equals = statement.find('=');
    if (equals == std::string::npos) {
        error = "a PARAM without a value: " + statement;
        return false;
    }
    std::string name = Trim(statement.substr(5, equals - 5));
    size_t bracket = name.find('[');
    if (bracket != std::string::npos)
        name = Trim(name.substr(0, bracket));
    std::string value = Trim(statement.substr(equals + 1));
    if (!value.empty() && value.front() == '{') {
        std::string inner = Trim(value.substr(1, value.rfind('}') - 1));
        if (StartsWith(inner, "program.env[")) {
            symbols.push_back({name, File::ENVIRONMENT, atoi(inner.c_str() + 12)});
            return true;
        }
        Vector4 v;
        const char* c = inner.c_str();
        for (int component = 0; component < 4 && *c != '\0'; component++) {
            char* end = nullptr;
            Set(v, component, strtof(c, &end));
            c = end;
            while (*c == ',' || isspace(static_cast<unsigned char>(*c)))
                c++;
        }
        symbols.push_back({name, File::CONSTANT, static_cast<int>(constants.size())});
        constants.push_back(v);
        return true;
    }
    if (StartsWith(value, "program.env[")) {
        symbols.push_back({name, File::ENVIRONMENT, atoi(value.c_str() + 12)});
        return true;
    }
    error = "a PARAM the model does not know: " + statement;
    return false;
}

// One operand: [-]register[.swizzle] for a source, register[.mask] for a destination.
bool VertexProgram::ParseOperand(std::string text, bool destination, Source& source, uint8_t& mask,
                                 std::string& error)
{
    text = Trim(text);
    if (!text.empty() && text.front() == '-') {
        source.negate = true;
        text = Trim(text.substr(1));
    }
    std::string rest;
    if (StartsWith(text, "vertex.") || StartsWith(text, "result.")) {
        bool input = StartsWith(text, "vertex.");
        static const char* const INPUTS[] = {"position", "normal", "color", "texcoord"};
        static const char* const RESULTS[] = {"position", "color.primary", "color.secondary", "fogcoord", "texcoord"};
        std::string name = text.substr(7);
        const char* const* names = input ? INPUTS : RESULTS;
        int count = input ? 4 : 5;
        int found = -1;
        size_t length = 0;
        for (int i = 0; i < count; i++) {
            if (StartsWith(name, names[i]) && strlen(names[i]) > length) {
                found = i;
                length = strlen(names[i]);
            }
        }
        if (found < 0) {
            error = "an unknown register: " + text;
            return false;
        }
        rest = name.substr(length);
        int index = found;
        bool texcoord = (input && found == 3) || (!input && found == 4);
        if (texcoord && !rest.empty() && rest.front() == '[') {
            index += atoi(rest.c_str() + 1);
            rest = rest.substr(rest.find(']') + 1);
        }
        source.file = input ? File::ATTRIBUTE : File::RESULT;
        source.index = index;
    } else {
        size_t end = 0;
        while (end < text.size() && (isalnum(static_cast<unsigned char>(text[end])) || text[end] == '_'))
            end++;
        const Symbol* symbol = Find(text.substr(0, end));
        if (symbol == nullptr) {
            error = "an unknown name: " + text;
            return false;
        }
        rest = text.substr(end);
        source.file = symbol->file;
        source.index = symbol->index;
        if (!rest.empty() && rest.front() == '[') {
            source.index += atoi(rest.c_str() + 1);
            rest = rest.substr(rest.find(']') + 1);
        }
    }
    if (rest.empty())
        return true;
    if (rest.front() != '.') {
        error = "an operand the model does not read: " + text;
        return false;
    }
    std::string letters = rest.substr(1);
    if (destination) {
        mask = 0;
        for (char c : letters) {
            if (Component(c) < 0) {
                error = "a bad mask: " + text;
                return false;
            }
            mask |= static_cast<uint8_t>(1u << Component(c));
        }
        return true;
    }
    if (letters.size() == 1 && Component(letters[0]) >= 0) {
        for (uint8_t& s : source.swizzle)
            s = static_cast<uint8_t>(Component(letters[0]));
        return true;
    }
    if (letters.size() != 4) {
        error = "a bad swizzle: " + text;
        return false;
    }
    for (int i = 0; i < 4; i++) {
        if (Component(letters[i]) < 0) {
            error = "a bad swizzle: " + text;
            return false;
        }
        source.swizzle[i] = static_cast<uint8_t>(Component(letters[i]));
    }
    return true;
}

bool VertexProgram::ParseInstruction(const std::string& statement, std::string& error)
{
    size_t space = statement.find_first_of(" \t");
    std::string name = statement.substr(0, space);
    Instruction instruction;
    instruction.opcode = -1;
    for (int i = 0; i < OPCODE_COUNT; i++) {
        if (name == OPCODE_NAMES[i])
            instruction.opcode = i;
    }
    if (instruction.opcode < 0 || space == std::string::npos) {
        error = "an instruction the model does not run: " + statement;
        return false;
    }
    std::vector<std::string> operands;
    std::string list = statement.substr(space + 1);
    size_t start = 0;
    while (start <= list.size()) {
        size_t comma = list.find(',', start);
        operands.push_back(list.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
    instruction.sourceCount = OPCODE_SOURCES[instruction.opcode];
    if (static_cast<int>(operands.size()) != instruction.sourceCount + 1) {
        error = "wrong operands: " + statement;
        return false;
    }
    Source destination;
    uint8_t unused = 0;
    if (!ParseOperand(operands[0], true, destination, instruction.mask, error))
        return false;
    instruction.file = destination.file;
    instruction.index = destination.index;
    for (int i = 0; i < instruction.sourceCount; i++) {
        if (!ParseOperand(operands[i + 1], false, instruction.sources[i], unused, error))
            return false;
    }
    instructions.push_back(instruction);
    return true;
}

// Walking back from the position's writes: an instruction is kept when it writes a register a kept instruction (or
// the position) reads. Registers written in parts stay needed (a conservative cut).
void VertexProgram::KeepWhatThePositionNeeds()
{
    std::vector<bool> needed(MAX_TEMPORARIES, false);
    std::vector<bool> keep(instructions.size(), false);
    for (size_t i = instructions.size(); i-- > 0;) {
        const Instruction& instruction = instructions[i];
        bool wanted = (instruction.file == File::RESULT && instruction.index == RESULT_POSITION) ||
                      (instruction.file == File::TEMPORARY && needed[instruction.index]);
        if (!wanted)
            continue;
        keep[i] = true;
        for (int s = 0; s < instruction.sourceCount; s++) {
            if (instruction.sources[s].file == File::TEMPORARY)
                needed[instruction.sources[s].index] = true;
        }
    }
    positionCode.clear();
    for (size_t i = 0; i < instructions.size(); i++) {
        if (keep[i])
            positionCode.push_back(instructions[i]);
    }
}

bool VertexProgram::Parse(const char* text, std::string& error)
{
    symbols.clear();
    constants.clear();
    instructions.clear();
    temporaries = 0;
    if (strncmp(text, "!!ARBvp1.0", 10) != 0) {
        error = "not an ARB vertex program";
        return false;
    }
    for (const std::string& statement : Statements(text)) {
        if (statement.empty() || StartsWith(statement, "OPTION"))
            continue;
        bool declaration = StartsWith(statement, "PARAM") || StartsWith(statement, "TEMP");
        if (StartsWith(statement, "ATTRIB") || StartsWith(statement, "OUTPUT") || StartsWith(statement, "ADDRESS")) {
            error = "a declaration the model does not read: " + statement;
            return false;
        }
        bool parsed = declaration ? ParseDeclaration(statement, error) : ParseInstruction(statement, error);
        if (!parsed)
            return false;
    }
    KeepWhatThePositionNeeds();
    return true;
}

int VertexProgram::Length() const
{
    return static_cast<int>(instructions.size());
}

Vector4 VertexProgram::Position(const Vector4* attributes, const Vector4* environment) const
{
    Vector4 temporary[MAX_TEMPORARIES];
    Vector4 position;
    position.w = 1.0f;
    auto read = [&](const Source& source) {
        Vector4 v;
        if (source.file == File::TEMPORARY)
            v = temporary[source.index];
        else if (source.file == File::ENVIRONMENT)
            v = environment[source.index];
        else if (source.file == File::CONSTANT)
            v = constants[source.index];
        else if (source.file == File::ATTRIBUTE)
            v = attributes[source.index];
        Vector4 r;
        for (int i = 0; i < 4; i++) {
            float value = Get(v, source.swizzle[i]);
            Set(r, i, source.negate ? -value : value);
        }
        return r;
    };
    for (const Instruction& instruction : positionCode) {
        Vector4 a = read(instruction.sources[0]);
        Vector4 b = instruction.sourceCount > 1 ? read(instruction.sources[1]) : Vector4();
        Vector4 c = instruction.sourceCount > 2 ? read(instruction.sources[2]) : Vector4();
        Vector4 r;
        float scalar = 0.0f;
        bool replicate = true;
        switch (instruction.opcode) {
        case DP3:
            scalar = a.x * b.x + a.y * b.y + a.z * b.z;
            break;
        case DP4:
            scalar = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
            break;
        case DPH:
            scalar = a.x * b.x + a.y * b.y + a.z * b.z + b.w;
            break;
        case EX2:
        case EXP:
            scalar = exp2f(a.x);
            break;
        case LG2:
        case LOG:
            scalar = log2f(fabsf(a.x));
            break;
        case POW:
            scalar = powf(a.x, b.x);
            break;
        case RCP:
            scalar = a.x != 0.0f ? 1.0f / a.x : 3.4e38f;
            break;
        case RSQ:
            scalar = a.x != 0.0f ? 1.0f / sqrtf(fabsf(a.x)) : 3.4e38f;
            break;
        case LIT: {
            replicate = false;
            float diffuse = std::max(a.x, 0.0f);
            float power = std::clamp(a.w, -128.0f, 128.0f);
            r = {1.0f, diffuse, a.x > 0.0f ? powf(std::max(a.y, 0.0f), power) : 0.0f, 1.0f};
            break;
        }
        case DST:
            replicate = false;
            r = {1.0f, a.y * b.y, a.z, b.w};
            break;
        case XPD:
            replicate = false;
            r = {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x, 0.0f};
            break;
        default:
            replicate = false;
            for (int i = 0; i < 4; i++) {
                float x = Get(a, i);
                float y = Get(b, i);
                float z = Get(c, i);
                const float values[OPCODE_COUNT] = {
                    fabsf(x), x + y, 0, 0, 0, 0, 0, 0, floorf(x), x - floorf(x), 0, 0, 0, x * y + z,
                    std::max(x, y), std::min(x, y), x, x * y, 0, 0, 0, x >= y ? 1.0f : 0.0f, x < y ? 1.0f : 0.0f,
                    x - y, 0,
                };
                Set(r, i, values[instruction.opcode]);
            }
            break;
        }
        if (replicate)
            r = {scalar, scalar, scalar, scalar};
        Vector4& target = instruction.file == File::RESULT ? position : temporary[instruction.index];
        for (int i = 0; i < 4; i++) {
            if (instruction.mask & (1u << i))
                Set(target, i, Get(r, i));
        }
    }
    return position;
}

} // namespace gpu_model
