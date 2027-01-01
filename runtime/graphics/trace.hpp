// Follows a black or broken value back through a shader to where it comes from. traced() adds to a translated shader that it writes down every
// register it sets, for a few of its runs; explain() reads that back and names, from the result on, what each bad value was made of: a constant, a
// texture, memory, or the first calculation that gave something that is not a number. The report gets kinds of operations and values, no code.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace nx {
constexpr uint32_t kTraceRuns = 3, kTraceSteps = 49152, kTraceHead = 16, kTraceWords = kTraceHead + kTraceRuns * (1 + 2 * kTraceSteps);

struct TraceStep {
    enum Kind { kRegister, kBlock, kConstant, kResult } kind;
    uint32_t to = 0;       // the register; a constant: its buffer
    int64_t at = -1;       // a constant's place in its buffer, -1: calculated
    bool in_block = false; // part of an instruction of several lines, whose inputs were read at its kBlock
    std::string from;      // what it is made of: text of the translator's, not for the report
};
struct TracePlan { std::string text; std::vector<TraceStep> steps; };

// `memory`: where the shader writes to on the card, kTraceWords words, zeros at first. Empty text: not possible.
TracePlan traced(const std::string &glsl, bool computes, uint64_t memory);
// Whether the first run wrote down gave something that is not a number (which includes infinity)
bool gives_no_number(const TracePlan &p, const uint32_t *words);
// `texture`: a name for a texture's number as the shader has it.
std::vector<std::string> explain(const TracePlan &p, const uint32_t *words, const std::function<std::string(uint32_t)> &texture);
}  // namespace nx
