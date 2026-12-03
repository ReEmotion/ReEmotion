#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "reemotion/ir/ps2_ir.hpp"

#include <cstdlib>
#include <set>
#include <string_view>

using namespace reemotion::ir;
namespace {
using O = reemotion::ps2::EeOpcode;
void put(std::vector<std::byte> &bytes, std::size_t at, unsigned width,
         std::uint64_t value) {
  for (unsigned i = 0; i < width; ++i)
    bytes[at + i] = std::byte((value >> (8 * i)) & 255);
}
std::uint64_t get(const std::vector<std::byte> &bytes, std::size_t at,
                  unsigned width) {
  std::uint64_t value = 0;
  for (unsigned i = 0; i < width; ++i)
    value |= std::to_integer<std::uint64_t>(bytes[at + i]) << (8 * i);
  return value;
}
Module single(std::uint32_t word = 0x24020001, std::uint32_t pc = 0x00100000) {
  Module out;
  out.entry_pc = pc;
  out.has_entry = true;
  out.image.bytes.resize(8);
  put(out.image.bytes, 0, 4, word);
  out.image.regions.push_back({pc, 8, 0, 8, 7, 4, pc});
  const auto decoded = reemotion::ps2::decode_ee_word(word, pc);
  REQUIRE(decoded);
  const auto instruction = lift_instruction(*decoded);
  REQUIRE(instruction);
  out.instructions.push_back(*instruction);
  out.required_features = 1;
  out.blocks.push_back({1, 0, 1, pc, 0, 1});
  out.source_spans.push_back({pc, 8, 0, source_digest(out.image.bytes)});
  return out;
}

} // namespace

TEST_CASE("IR source checksums match standard CRC32C vectors") {
  CHECK(source_digest({}) == 0);
  for (const auto &[text, expected] : std::array{
           std::pair<std::string_view, std::uint32_t>{"abc", 0x364b3fb7},
           std::pair<std::string_view, std::uint32_t>{"123456789", 0xe3069283}})
    CHECK(source_digest(std::as_bytes(std::span(text.data(), text.size()))) ==
          expected);
}

TEST_CASE("IR lifting retains canonical operands and derives costs") {
  struct Vector {
    std::uint32_t word;
    O opcode;
    std::uint32_t cost;
  };
  constexpr Vector cases[]{
      {0x3c028000, O::LUI, 1},     {0x24838000, O::ADDIU, 1},
      {0x34c5ffff, O::ORI, 1},     {0x8d07fffc, O::LW, 2},
      {0x31491234, O::ANDI, 1},    {0x116c0003, O::BEQ, 3},
      {0x000e6fc0, O::SLL, 1},     {0xa20f0004, O::SB, 2},
      {0x8251ffff, O::LB, 2},      {0x1674ffff, O::BNE, 3},
      {0x03e00008, O::JR, 3},      {0x02d7a825, O::OR, 1},
      {0x0c040000, O::JAL, 3},     {0x0000000c, O::SYSCALL, 4},
      {0x03ffffcc, O::SYSCALL, 4}, {0x4a000038, O::VCALLMS, 6},
      {0x4a1ffff8, O::VCALLMS, 6}, {0x4a00d839, O::VCALLMSR, 6},
      {0x401a7800, O::MFC0, 4},    {0x409a8000, O::MTC0, 4},
      {0x2b410059, O::SLTI, 1},    {0xac620000, O::SW, 2},
      {0x0000000f, O::SYNC_L, 4},  {0x0000040f, O::SYNC_P, 4},
      {0xbd070000, O::CACHE, 4},   {0x42000002, O::TLBWI, 4},
      {0x0340f809, O::JALR, 3},    {0x04400001, O::BLTZ, 3},
      {0x00641021, O::ADDU, 1},    {0x00641023, O::SUBU, 1},
      {0x00641024, O::AND, 1},     {0x00641026, O::XOR, 1},
      {0x00641027, O::NOR, 1},     {0x0064102a, O::SLT, 1},
      {0x0064102b, O::SLTU, 1},    {0x0064102d, O::DADDU, 1},
      {0x0064102f, O::DSUBU, 1},   {0x0064100a, O::MOVZ, 1},
      {0x0064100b, O::MOVN, 1},    {0x00641018, O::MULT, 1},
      {0x00641019, O::MULTU, 1},   {0x706414a9, O::POR, 1},
      {0x70641018, O::MULT1, 1},   {0x70641019, O::MULTU1, 1},
      {0x0064001a, O::DIV, 1},     {0x0064001b, O::DIVU, 1},
      {0x7064001a, O::DIV1, 1},    {0x7064001b, O::DIVU1, 1},
      {0x00001010, O::MFHI, 1},    {0x00001012, O::MFLO, 1},
      {0x70001010, O::MFHI1, 1},   {0x70001012, O::MFLO1, 1},
      {0x00600013, O::MTLO, 1},    {0x000411c2, O::SRL, 1},
      {0x000411c3, O::SRA, 1},     {0x000411f8, O::DSLL, 1},
      {0x000411fa, O::DSRL, 1},    {0x000411fb, O::DSRA, 1},
      {0x000411fc, O::DSLL32, 1},  {0x000411fe, O::DSRL32, 1},
      {0x000411ff, O::DSRA32, 1},  {0x00641004, O::SLLV, 1},
      {0x00641006, O::SRLV, 1},    {0x00641007, O::SRAV, 1},
      {0x00641014, O::DSLLV, 1},   {0x00641016, O::DSRLV, 1},
      {0x00641017, O::DSRAV, 1},   {0x2062ffff, O::ADDI, 1},
      {0x6462ffff, O::DADDIU, 1},  {0x2c62ffff, O::SLTIU, 1},
      {0x3862ffff, O::XORI, 1},    {0x9062ffff, O::LBU, 2},
      {0x8462ffff, O::LH, 2},      {0x9462ffff, O::LHU, 2},
      {0xdc62ffff, O::LD, 2},      {0xfc62ffff, O::SD, 2},
      {0xa462ffff, O::SH, 2},      {0x7862fff0, O::LQ, 2},
      {0x7c62fff0, O::SQ, 2},      {0xc462ffff, O::LWC1, 2},
      {0xe462ffff, O::SWC1, 2},    {0x0461ffff, O::BGEZ, 3},
      {0x0471ffff, O::BGEZAL, 3},  {0x1c60ffff, O::BGTZ, 3},
      {0x1860ffff, O::BLEZ, 3},    {0x5064ffff, O::BEQL, 3},
      {0x5464ffff, O::BNEL, 3},    {0x08040000, O::J, 3},
      {0x000001cd, O::BREAK, 4},

      {0x70641428, O::PADDUW, 1},  {0x00600011, O::MTHI, 1},
      {0x70600011, O::MTHI1, 1},   {0x70600013, O::MTLO1, 1},
      {0x00600029, O::MTSA, 1},    {0x4842e000, O::CFC2, 6},
      {0x48c4e000, O::CTC2, 6},    {0x48230800, O::QMFC2, 6},
      {0x48a30801, O::QMTC2, 6},   {0x4be0006c, O::VSUB, 6},
      {0x4be10b7d, O::VSQI, 6},    {0x4b000bff, O::VISWR, 6},
      {0x4a000070, O::VIADD, 6},   {0x44021800, O::MFC1, 5},
      {0x4be208e8, O::VADD, 6},    {0x4be208ea, O::VMUL, 6},
      {0x4be208eb, O::VMAX, 6},    {0x4be208ef, O::VMINI, 6},
      {0x4a0208f1, O::VISUB, 6},   {0x4a0208f4, O::VIAND, 6},
      {0x4a0208f5, O::VIOR, 6},    {0x44821800, O::MTC1, 5},
      {0x4be208e9, O::VMADD, 6},   {0x4be208ed, O::VMSUB, 6},
      {0x4be20abc, O::VADDA, 6},   {0x4be20afc, O::VSUBA, 6},
      {0x4be20abe, O::VMULA, 6},   {0x4be20abd, O::VMADDA, 6},
      {0x4be20afd, O::VMSUBA, 6},  {0x4442f800, O::CFC1, 5},
      {0x44c2f800, O::CTC1, 5},    {0x46010018, O::ADDA_S, 5},
      {0x9c62ffff, O::LWU, 2},     {0x68620007, O::LDL, 2},
      {0x6c620000, O::LDR, 2},     {0x88620003, O::LWL, 2},
      {0x98620000, O::LWR, 2},     {0xb0620007, O::SDL, 2},
      {0xb4620000, O::SDR, 2},     {0xa8620003, O::SWL, 2},
      {0xb8620000, O::SWR, 2},     {0x42000039, O::DI, 4},
      {0x42000038, O::EI, 4},      {0x42000018, O::ERET, 4},
      {0x46041880, O::ADD_S, 5},   {0x46041881, O::SUB_S, 5},
      {0x46041882, O::MUL_S, 5},   {0x46041883, O::DIV_S, 5},
      {0x46040084, O::SQRT_S, 5},  {0x46001885, O::ABS_S, 5},
      {0x46001886, O::MOV_S, 5},   {0x46001887, O::NEG_S, 5},
      {0x46041896, O::RSQRT_S, 5}, {0x46041819, O::SUBA_S, 5},
      {0x4604181a, O::MULA_S, 5},  {0x4604189c, O::MADD_S, 5},
      {0x4604189d, O::MSUB_S, 5},  {0x4604181e, O::MADDA_S, 5},
      {0x4604181f, O::MSUBA_S, 5}, {0x460418a8, O::MAX_S, 5},
      {0x460418a9, O::MIN_S, 5},   {0x46041830, O::C_F_S, 5},
      {0x46041832, O::C_EQ_S, 5},  {0x46041834, O::C_LT_S, 5},
      {0x46041836, O::C_LE_S, 5},  {0x468018a0, O::CVT_S_W, 5},
      {0x460018a4, O::CVT_W_S, 5}, {0x45000001, O::BC1F, 3},
      {0x45010001, O::BC1T, 3},    {0x45020001, O::BC1FL, 3},
      {0x45030001, O::BC1TL, 3},   {0x4be208c0, O::VADDX, 6},
      {0x4be208c1, O::VADDY, 6},   {0x4be208c2, O::VADDZ, 6},
      {0x4be208c3, O::VADDW, 6},   {0x4be208c4, O::VSUBX, 6},
      {0x4be208c5, O::VSUBY, 6},   {0x4be208c6, O::VSUBZ, 6},
      {0x4be208c7, O::VSUBW, 6},   {0x4be208c8, O::VMADDX, 6},
      {0x4be208c9, O::VMADDY, 6},  {0x4be208ca, O::VMADDZ, 6},
      {0x4be208cb, O::VMADDW, 6},  {0x4be208cc, O::VMSUBX, 6},
      {0x4be208cd, O::VMSUBY, 6},  {0x4be208ce, O::VMSUBZ, 6},
      {0x4be208cf, O::VMSUBW, 6},  {0x4be208d0, O::VMAXX, 6},
      {0x4be208d1, O::VMAXY, 6},   {0x4be208d2, O::VMAXZ, 6},
      {0x4be208d3, O::VMAXW, 6},   {0x4be208d4, O::VMINIX, 6},
      {0x4be208d5, O::VMINIY, 6},  {0x4be208d6, O::VMINIZ, 6},
      {0x4be208d7, O::VMINIW, 6},  {0x4be208d8, O::VMULX, 6},
      {0x4be208d9, O::VMULY, 6},   {0x4be208da, O::VMULZ, 6},
      {0x4be208db, O::VMULW, 6},   {0x4be2083c, O::VADDAX, 6},
      {0x4be2083d, O::VADDAY, 6},  {0x4be2083e, O::VADDAZ, 6},
      {0x4be2083f, O::VADDAW, 6},  {0x4be2087c, O::VSUBAX, 6},
      {0x4be2087d, O::VSUBAY, 6},  {0x4be2087e, O::VSUBAZ, 6},
      {0x4be2087f, O::VSUBAW, 6},  {0x4be208bc, O::VMADDAX, 6},
      {0x4be208bd, O::VMADDAY, 6}, {0x4be208be, O::VMADDAZ, 6},
      {0x4be208bf, O::VMADDAW, 6}, {0x4be208fc, O::VMSUBAX, 6},
      {0x4be208fd, O::VMSUBAY, 6}, {0x4be208fe, O::VMSUBAZ, 6},
      {0x4be208ff, O::VMSUBAW, 6}, {0x4be209bc, O::VMULAX, 6},
      {0x4be209bd, O::VMULAY, 6},  {0x4be209be, O::VMULAZ, 6},
      {0x4be209bf, O::VMULAW, 6},  {0x4be008dc, O::VMULQ, 6},
      {0x4be008dd, O::VMAXI, 6},   {0x4be008de, O::VMULI, 6},
      {0x4be008df, O::VMINII, 6},  {0x4be008e0, O::VADDQ, 6},
      {0x4be008e1, O::VMADDQ, 6},  {0x4be008e2, O::VADDI, 6},
      {0x4be008e3, O::VMADDI, 6},  {0x4be008e4, O::VSUBQ, 6},
      {0x4be008e5, O::VMSUBQ, 6},  {0x4be008e6, O::VSUBI, 6},
      {0x4be008e7, O::VMSUBI, 6},  {0x4be009fc, O::VMULAQ, 6},
      {0x4be009fe, O::VMULAI, 6},  {0x4be00a3c, O::VADDAQ, 6},
      {0x4be00a3d, O::VMADDAQ, 6}, {0x4be00a3e, O::VADDAI, 6},
      {0x4be00a3f, O::VMADDAI, 6}, {0x4be00a7c, O::VSUBAQ, 6},
      {0x4be00a7d, O::VMSUBAQ, 6}, {0x4be00a7e, O::VSUBAI, 6},
      {0x4be00a7f, O::VMSUBAI, 6}, {0x4a820bbc, O::VDIV, 6},
      {0x4b0203bd, O::VSQRT, 6},   {0x4a620bbe, O::VRSQRT, 6},
      {0x4a0003bf, O::VWAITQ, 6},  {0x4be209fd, O::VABS, 6},
      {0x4be2097c, O::VFTOI0, 6},  {0x4be2097d, O::VFTOI4, 6},
      {0x4be2097e, O::VFTOI12, 6}, {0x4be2097f, O::VFTOI15, 6},
      {0x4be2093c, O::VITOF0, 6},  {0x4be2093d, O::VITOF4, 6},
      {0x4be2093e, O::VITOF12, 6}, {0x4be2093f, O::VITOF15, 6},
      {0x4be20b3c, O::VMOVE, 6},   {0x4be20b3d, O::VMR32, 6},
      {0x4bc20afe, O::VOPMULA, 6}, {0x4bc208ee, O::VOPMSUB, 6},
      {0x4a0002ff, O::VNOP, 6},    {0x4a020c32, O::VIADDI, 6},
      {0x4be20bfd, O::VMFIR, 6},   {0x4a420bfc, O::VMTIR, 6},
      {0x4be20b7c, O::VLQI, 6},    {0x4be20b7e, O::VLQD, 6},
      {0x4be20b7f, O::VSQD, 6},    {0x4b020bfe, O::VILWR, 6},
      {0x4be2043d, O::VRGET, 6},   {0x4be2043c, O::VRNEXT, 6},
      {0x4a600c3e, O::VRINIT, 6},  {0x4a200c3f, O::VRXOR, 6},
      {0x4bc209ff, O::VCLIP, 6},
  };
  for (const auto &item : cases) {
    const auto fixture = single(item.word);
    const auto &instruction = fixture.instructions[0];
    CHECK(instruction.opcode == item.opcode);
    CHECK(instruction.cost_key == item.cost);
    CHECK(instruction.source_encoding == item.word);
    CHECK(instruction.unit == Unit::ee);
    CHECK(instruction.source_bytes == 4);
    const auto bytes = serialize_module(fixture);
    REQUIRE(bytes);
    const auto parsed = parse_module(*bytes);
    REQUIRE(parsed);
    const auto repeated = serialize_module(*parsed);
    REQUIRE(repeated);
    CHECK(*repeated == *bytes);
  }
  auto decoded = reemotion::ps2::decode_ee_word(0x24020001, 0x100000);
  REQUIRE(decoded);
  decoded->operands[0].index = 3;
  CHECK_FALSE(lift_instruction(*decoded));
}

TEST_CASE("Q macro IR retains scalar component schemas and implicit Q") {
  const std::pair<std::uint32_t, const char *> cases[]{
      {0x4a820bbc, "ee.vdiv vu0.vf1:i32[mask=8], component2(0), "
                   "vu0.vf2:i32[mask=4], component2(1)"},
      {0x4b0203bd, "ee.vsqrt vu0.vf2:i32[mask=2], component2(2)"},
      {0x4a620bbe, "ee.vrsqrt vu0.vf1:i32[mask=1], component2(3), "
                   "vu0.vf2:i32[mask=8], component2(0)"},
      {0x4a0003bf, "ee.vwaitq  [pc="}};
  for (const auto &[word, expected] : cases) {
    auto m = single(word);
    auto text = format_module(m);
    REQUIRE(text);
    CHECK(text->find(expected) != std::string::npos);
    auto wire = serialize_module(m);
    REQUIRE(wire);
    auto parsed = parse_module(*wire);
    REQUIRE(parsed);
    CHECK(parsed->instructions[0].operands == m.instructions[0].operands);
    if (word != 0x4a0003bf) {
      auto bad = m;
      bad.instructions[0].operands[1].value = 4;
      CHECK_FALSE(verify_module(bad));
      bad = m;
      bad.instructions[0].operands[0].lane_mask = 15;
      CHECK_FALSE(verify_module(bad));
      bad = m;
      bad.instructions[0].operands[1].kind =
          reemotion::ps2::OperandKind::unsigned_immediate;
      CHECK_FALSE(verify_module(bad));
    }
  }
  auto obsolete = single(0x4be008dc);
  obsolete.instructions[0].opcode = static_cast<O>(0x010000da);
  CHECK_FALSE(verify_module(obsolete));
}

TEST_CASE("Unary transfer and outer macro IR retains precise source masks") {
  for (auto word : {0x4a020c32u, 0x4a420bfcu, 0x4a600c3eu, 0x4bc209ffu}) {
    auto m = single(word);
    auto wire = serialize_module(m);
    REQUIRE(wire);
    auto parsed = parse_module(*wire);
    REQUIRE(parsed);
    CHECK(parsed->instructions[0].operands == m.instructions[0].operands);
    m.instructions[0].operands[0].width = 64;
    CHECK_FALSE(verify_module(m));
  }
  auto rotate = single(0x4b420b3d);
  CHECK(rotate.instructions[0].opcode == O::VMR32);
  CHECK(rotate.instructions[0].operands[0].lane_mask == 10);
  CHECK(rotate.instructions[0].operands[1].lane_mask == 5);
  auto text = format_module(rotate);
  REQUIRE(text);
  CHECK(text->find("ee.vmr32") != std::string::npos);
  auto wire = serialize_module(rotate);
  REQUIRE(wire);
  auto parsed = parse_module(*wire);
  REQUIRE(parsed);
  CHECK(parsed->instructions[0].operands == rotate.instructions[0].operands);
  rotate.instructions[0].operands[1].lane_mask = 10;
  CHECK_FALSE(verify_module(rotate));

  for (auto word : {0x4bc20afeu, 0x4bc208eeu}) {
    auto outer = single(word);
    auto &ins = outer.instructions[0];
    CHECK(ins.operands[ins.operand_count - 1].value == 14);
    ins.operands[ins.operand_count - 1].value = 15;
    CHECK_FALSE(verify_module(outer));
  }
  auto nop = single(0x4a0002ff);
  CHECK(nop.instructions[0].operand_count == 0);
  nop.instructions[0].operand_count = 1;
  CHECK_FALSE(verify_module(nop));
}

TEST_CASE("COP1 IR retains typed operands stable IDs text and branch-slot "
          "dependencies") {
  struct Vector {
    std::uint32_t word;
    const char *text;
  };
  const Vector vectors[]{
      {0x46041880, "ee.add.s fpr.r2:i32, fpr.r3:i32, fpr.r4:i32"},
      {0x46040084, "ee.sqrt.s fpr.r2:i32, fpr.r4:i32"},
      {0x4604181e, "ee.madda.s fpr.r3:i32, fpr.r4:i32"},
      {0x46041830, "ee.c.f.s fpr.r3:i32, fpr.r4:i32"},
      {0x45030001, "ee.bc1tl target32(0x00100008)"}};
  for (const auto &vector : vectors) {
    auto fixture = single(vector.word);
    const auto encoded = serialize_module(fixture);
    REQUIRE(encoded);
    CHECK(get(*encoded, 8, 2) == 3);
    CHECK(get(*encoded, 10, 2) == 0);
    auto parsed = parse_module(*encoded);
    REQUIRE(parsed);
    CHECK(parsed->instructions[0].operands == fixture.instructions[0].operands);
    auto text = format_module(*parsed);
    REQUIRE(text);
    CHECK(text->find(vector.text) != std::string::npos);
    parsed->instructions[0].operands[0].width = 64;
    CHECK_FALSE(verify_module(*parsed));
  }
  auto fixture = single(0x45020001);
  const CodeRange range{fixture.entry_pc, 8};
  auto lifted = lift_image(fixture.image, fixture.entry_pc, {&range, 1});
  REQUIRE(lifted);
  CHECK(lifted->instructions[0].opcode == O::BC1FL);
  CHECK(lifted->instructions[0].cost_key == 3);
  CHECK(lifted->instructions[0].operand_count == 1);
  CHECK(lifted->blocks[0].source_span_count == 2);
  CHECK(lifted->source_spans[1].guest_start == fixture.entry_pc + 4);
  CHECK(lifted->source_spans[1].byte_count == 4);
}

TEST_CASE("SYSCALL IR preserves code20 and system cost in wire and text") {
  struct Vector {
    std::uint32_t word, code;
    const char *text;
  };
  constexpr Vector cases[]{
      {0x0000000c, 0,
       "ee.syscall uimm20(0) [pc=0x00100000, word=0x0000000c, cost=4]"},
      {0x0000004c, 1,
       "ee.syscall uimm20(1) [pc=0x00100000, word=0x0000004c, cost=4]"},
      {0x0200000c, 0x80000,
       "ee.syscall uimm20(524288) [pc=0x00100000, word=0x0200000c, cost=4]"},
      {0x03ffffcc, 0xfffff,
       "ee.syscall uimm20(1048575) [pc=0x00100000, word=0x03ffffcc, cost=4]"},
  };
  for (const auto &item : cases) {
    CAPTURE(item.code);
    auto fixture = single(item.word);
    // A syscall needs its own word, without a fabricated delay-slot word.
    fixture.image.bytes.resize(4);
    fixture.image.regions[0].byte_count = fixture.image.regions[0].memory_size =
        4;
    fixture.source_spans[0].byte_count = 4;
    fixture.source_spans[0].digest = source_digest(fixture.image.bytes);
    REQUIRE(verify_module(fixture));
    const auto &instruction = fixture.instructions[0];
    CHECK(instruction.opcode == O::SYSCALL);
    CHECK(instruction.cost_key == 4);
    CHECK(instruction.operand_count == 1);
    const Operand code{reemotion::ps2::OperandKind::unsigned_immediate,
                       reemotion::ps2::RegisterBank::none,
                       0,
                       20,
                       0,
                       item.code};
    CHECK(instruction.operands[0] == code);
    CHECK(instruction.operands[1] == Operand{});
    CHECK(instruction.operands[2] == Operand{});
    const auto bytes = serialize_module(fixture);
    REQUIRE(bytes);
    const auto at = static_cast<std::size_t>(get(*bytes, 64, 8));
    CHECK(get(*bytes, 8, 2) == 3);
    CHECK(get(*bytes, at, 4) == 48);
    CHECK(get(*bytes, at + 4, 4) == 0x0100006a);
    CHECK(get(*bytes, at + 12, 4) == 4);
    CHECK(get(*bytes, at + 16, 8) == item.word);
    CHECK(get(*bytes, at + 24, 2) == 1);
    CHECK(get(*bytes, at + 32, 1) == 3);
    CHECK(get(*bytes, at + 33, 1) == 0);
    CHECK(get(*bytes, at + 34, 2) == 0);
    CHECK(get(*bytes, at + 36, 2) == 20);
    CHECK(get(*bytes, at + 40, 8) == item.code);
    const auto parsed = parse_module(*bytes);
    REQUIRE(parsed);
    CHECK(parsed->instructions[0].operands == instruction.operands);
    CHECK(parsed->image.bytes == fixture.image.bytes);
    const auto repeated = serialize_module(*parsed);
    REQUIRE(repeated);
    CHECK(*repeated == *bytes);
    const auto text = format_module(*parsed);
    REQUIRE(text);
    CHECK(text->find(item.text) != std::string::npos);
    // Re-lift may not accept a caller-invented code distinct from the word.
    auto decoded = reemotion::ps2::decode_ee_word(item.word, fixture.entry_pc);
    REQUIRE(decoded);
    decoded->operands[0].value ^= 1;
    CHECK_FALSE(lift_instruction(*decoded));
  }
}

TEST_CASE("SYSCALL IR rejects malformed system cost and code operands") {
  const auto valid = serialize_module(single(0x03ffffcc));
  REQUIRE(valid);
  const auto at = static_cast<std::size_t>(get(*valid, 64, 8));
  struct Mutation {
    std::size_t offset;
    unsigned width;
    std::uint64_t value;
  };
  constexpr Mutation mutations[]{
      {12, 4, 1},  {24, 2, 0}, {32, 1, 2}, {33, 1, 1},        {34, 2, 3},
      {36, 2, 16}, {38, 1, 1}, {40, 8, 4}, {40, 8, 0x100000},
  };
  for (const auto &mutation : mutations) {
    CAPTURE(mutation.offset);
    CAPTURE(mutation.value);
    auto bytes = *valid;
    put(bytes, at + mutation.offset, mutation.width, mutation.value);
    const auto parsed = parse_module(bytes);
    REQUIRE_FALSE(parsed);
    CHECK(parsed.error().kind == IrErrorKind::malformed);
  }
  auto fixture = single(0x0000000c);
  fixture.instructions[0].operands[1].value = 4;
  CHECK_FALSE(verify_module(fixture));
}
TEST_CASE(
    "Additional vector and integer macro IR schemas round-trip independently") {
  for (auto word : {0x4be208e8u, 0x4be208eau, 0x4be208ebu, 0x4be208efu,
                    0x4a0208f1u, 0x4a0208f4u, 0x4a0208f5u}) {
    auto fixture = single(word);
    auto encoded = serialize_module(fixture);
    REQUIRE(encoded);
    auto parsed = parse_module(*encoded);
    REQUIRE(parsed);
    CHECK(parsed->instructions[0].opcode == fixture.instructions[0].opcode);
    CHECK(parsed->instructions[0].operands == fixture.instructions[0].operands);
    CHECK(parsed->instructions[0].cost_key == 6);
    auto text = format_module(*parsed);
    REQUIRE(text);
    CHECK(text->find(reemotion::ps2::ee_mnemonic(
              fixture.instructions[0].opcode)) != std::string::npos);
    if (reemotion::ps2::ee_is_vu_vector_macro(fixture.instructions[0].opcode)) {
      CHECK(fixture.instructions[0].operand_count == 4);
      fixture.instructions[0].operands[1].lane_mask = 0;
    } else {
      CHECK(fixture.instructions[0].operand_count == 3);
      fixture.instructions[0].operands[1].index = 16;
    }
    CHECK_FALSE(verify_module(fixture));
  }
}

TEST_CASE("ACC IR retains implicit destination and redundant source masks") {
  for (auto word :
       {0x4be20abcu, 0x4be20afcu, 0x4be20abeu, 0x4be20abdu, 0x4be20afdu}) {
    auto fixture = single(word);
    auto encoded = serialize_module(fixture);
    REQUIRE(encoded);
    auto parsed = parse_module(*encoded);
    REQUIRE(parsed);
    const auto &instruction = parsed->instructions[0];
    CHECK(instruction.operand_count == 3);
    CHECK(instruction.operands[0].index == 1);
    CHECK(instruction.operands[1].index == 2);
    CHECK(instruction.operands[2].value == 15);
    CHECK(instruction.operands[3] == Operand{});
    CHECK(instruction.operands == fixture.instructions[0].operands);
    auto repeated = serialize_module(*parsed);
    REQUIRE(repeated);
    CHECK(*repeated == *encoded);
    for (unsigned mutation = 0; mutation < 4; ++mutation) {
      auto invalid = fixture;
      auto &i = invalid.instructions[0];
      if (mutation == 0)
        i.operands[0].lane_mask = 0;
      if (mutation == 1)
        i.operands[1].index = 32;
      if (mutation == 2)
        i.operand_count = 4;
      if (mutation == 3)
        i.cost_key = 1;
      CHECK_FALSE(verify_module(invalid));
    }
  }
}

TEST_CASE("Broadcast IR distinguishes destination masks from the scalar read") {
  for (auto word : {0x4b0208c1u, 0x4b02083du}) {
    auto fixture = single(word);
    const bool acc = fixture.instructions[0].operand_count == 3;
    const auto target = acc ? 1u : 2u;
    CHECK(fixture.instructions[0].operands[target].lane_mask == 4);
    CHECK(fixture.instructions[0].operands[acc ? 0u : 1u].lane_mask == 8);
    auto bytes = serialize_module(fixture);
    REQUIRE(bytes);
    auto parsed = parse_module(*bytes);
    REQUIRE(parsed);
    CHECK(parsed->instructions[0].operands == fixture.instructions[0].operands);
    fixture.instructions[0].operands[target].lane_mask = 8;
    CHECK_FALSE(verify_module(fixture));
  }
}

TEST_CASE("SYSCALL as a branch slot retains independent canonical source") {
  auto fixture = single(0x1000ffff);
  put(fixture.image.bytes, 4, 4, 0x0000000c);
  fixture.source_spans[0].digest = source_digest(fixture.image.bytes);
  const auto decoded = reemotion::ps2::decode_ee_word(0x0000000c, 0x100004);
  REQUIRE(decoded);
  const auto slot = lift_instruction(*decoded);
  REQUIRE(slot);
  fixture.instructions.push_back(*slot);
  fixture.blocks.push_back({2, 1, 1, 0x100004, 1, 1});
  fixture.source_spans.push_back(
      {0x100004, 4, 4,
       source_digest(std::span(fixture.image.bytes).subspan(4))});
  REQUIRE(verify_module(fixture));
  const auto bytes = serialize_module(fixture);
  REQUIRE(bytes);
  const auto parsed = parse_module(*bytes);
  REQUIRE(parsed);
  CHECK(parsed->instructions[1].opcode == O::SYSCALL);
  CHECK(parsed->instructions[1].cost_key == 4);
  CHECK(parsed->blocks[0].instruction_count == 1);
  CHECK(parsed->source_spans[0].byte_count == 8);
  CHECK(parsed->source_spans[1].guest_start == 0x100004);
}

TEST_CASE("IR wire layout matches the documented ADDIU byte example") {
  const auto fixture = single();
  const auto bytes = serialize_module(fixture);
  REQUIRE(bytes);
  CHECK(bytes->size() == 328);
  CHECK(get(*bytes, 8, 2) == 3);
  CHECK(get(*bytes, 10, 2) == 0);
  CHECK(get(*bytes, 12, 4) == 144);
  CHECK(get(*bytes, 16, 8) == 328);
  CHECK(get(*bytes, 56, 8) == 184);
  CHECK(get(*bytes, 64, 8) == 216);
  CHECK(get(*bytes, 72, 8) == 296);
  const std::array<std::uint8_t, 80> golden{
      0x50, 0, 0, 0,    3,    0, 0, 1, 0, 0, 0x10, 0, 1, 0, 0, 0,
      1,    0, 2, 0x24, 0,    0, 0, 0, 3, 0, 1,    4, 0, 0, 0, 0,
      1,    1, 2, 0,    0x40, 0, 0, 0, 0, 0, 0,    0, 0, 0, 0, 0,
      1,    1, 0, 0,    0x20, 0, 0, 0, 0, 0, 0,    0, 0, 0, 0, 0,
      2,    0, 0, 0,    0x10, 0, 0, 0, 1, 0, 0,    0, 0, 0, 0, 0,
  };
  for (std::size_t i = 0; i < golden.size(); ++i)
    CHECK(std::to_integer<unsigned>((*bytes)[216 + i]) == golden[i]);
}

TEST_CASE("IR text output has stable typed instructions and snapshot layout") {
  const auto fixture = single();
  const auto text = format_module(fixture);
  REQUIRE(text);
  constexpr std::string_view expected =
      "; ReEmotion PS2 IR text v3 (wire 3.0)\n"
      "module @m1 [unit=ee, address_bits=32, source_bits=32, "
      "semantic_profile=1, timing_profile=1, required_features=1, "
      "source_image=@image1, entry=0x00100000] {\n"
      "  image @image1 {\n"
      "    region @r0 [address=0x00100000, physical=0x00100000, initialized=8, "
      "memory=8, zero_fill=0, flags=7, alignment=4] {\n"
      "      data [address=0x00100000, image_offset=0] = bytes "
      "\"\\x01\\x00\\x02$\\x00\\x00\\x00\\x00\"\n"
      "    }\n"
      "  }\n"
      "  source_span @s0 [pc=0x00100000, bytes=8, image_offset=0, "
      "crc32c=0xe5756489]\n"
      "\n"
      "  block %b1 [pc=0x00100000, first=0, count=1, deps=[@s0]]:\n"
      "    ee.addiu gpr.r2:i64, gpr.r0:i32, simm16(1) [pc=0x00100000, "
      "word=0x24020001, cost=1]\n"
      "}\n";
  CHECK(*text == expected);
  const auto bytes = serialize_module(fixture);
  REQUIRE(bytes);
  const auto parsed = parse_module(*bytes);
  REQUIRE(parsed);
  const auto restored = format_module(*parsed);
  REQUIRE(restored);
  CHECK(*restored == expected);
  auto malformed = fixture;
  malformed.instructions[0].operands[0].index = 3;
  CHECK_FALSE(format_module(malformed));
  const auto negative = single(0x24838000);
  const auto signed_text = format_module(negative);
  REQUIRE(signed_text);
  CHECK(signed_text->find("simm16(-32768)") != std::string::npos);
  const auto jump = single(0x0c040000);
  const auto target_text = format_module(jump);
  REQUIRE(target_text);
  CHECK(target_text->find("ee.jal target32(0x00100000)") != std::string::npos);
}

TEST_CASE("IR parsing rejects corrupt wire fields and extents") {
  const auto fixture = single();
  const auto valid = serialize_module(fixture);
  REQUIRE(valid);
  struct Mutation {
    std::size_t at;
    unsigned width;
    std::uint64_t value;
  };
  constexpr Mutation cases[]{
      {0, 1, 0},
      {8, 2, 1},
      {8, 2, 2},
      {10, 2, 1},
      {12, 4, 95},
      {16, 8, 255},
      {24, 4, 0},
      {28, 1, 2},
      {29, 1, 64},
      {30, 2, 64},
      {32, 4, 2},
      {36, 4, 2},
      {40, 8, 2},
      {40, 8, 1ULL << 63},
      {48, 4, 0xffffffff},
      {52, 4, 0xffffffff},
      {56, 8, 0xffffffffffffffffULL},
      {64, 8, 120},
      {72, 8, 200},
      {80, 4, 0xffffffff},
      {84, 4, 1},
      {88, 8, 2},
      {184, 4, 0},
      {188, 4, 1},
      {192, 4, 2},
      {196, 4, 1},
      {200, 4, 0x100004},
      {204, 4, 1},
      {208, 4, 1},
      {212, 4, 0},
      {216, 4, 79},
      {220, 4, 0x0100ffff},
      {224, 4, 0x100001},
      {228, 4, 3},
      {236, 4, 1},
      {240, 2, 4},
      {242, 1, 2},
      {243, 1, 8},
      {244, 4, 1},
      {248, 1, 2},
      {249, 1, 0},
      {250, 2, 32},
      {252, 2, 32},
      {254, 1, 1},
      {255, 1, 1},
      {256, 8, 1},
      {280, 2, 8},
      {288, 8, 2},
      {296, 4, 0x100004},
      {300, 4, 12},
      {304, 8, 1},
      {312, 1, 0},
      {316, 4, 1},
      {96, 4, 0x100004},
      {100, 4, 0},
      {100, 4, 2},
      {104, 8, 0},
      {112, 4, 0xffffffff},
      {116, 4, 32},
      {120, 8, 0},
      {128, 8, 0xffffffffffffffffULL},
      {136, 1, 0},
      {140, 4, 1},
      {144, 4, 0x100001},
      {148, 4, 4},
      {152, 4, 9},
      {156, 4, 8},
      {160, 8, 1},
      {168, 4, 3},
      {176, 8, 1},
  };
  for (const auto &change : cases) {
    CAPTURE(change.at);
    auto bytes = *valid;
    put(bytes, change.at, change.width, change.value);
    CHECK_FALSE(parse_module(bytes));
  }
  for (std::size_t size = 0; size < valid->size(); ++size)
    CHECK_FALSE(parse_module(std::span(*valid).first(size)));
  auto appended = *valid;
  appended.push_back(std::byte{0});
  CHECK_FALSE(parse_module(appended));
}

TEST_CASE("IR verification checks source identity and block dependencies") {
  const auto original = single();
  SUBCASE("Forged operands") {
    auto fixture = original;
    fixture.instructions[0].operands[0].width = 32;
    CHECK_FALSE(verify_module(fixture));
  }
  SUBCASE("Changed source with a freshly calculated digest still invalidates "
          "the record") {
    auto fixture = original;
    fixture.image.bytes[0] = std::byte{2};
    fixture.source_spans[0].digest = source_digest(fixture.image.bytes);
    const auto result = verify_module(fixture);
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == IrErrorKind::source_mismatch);
  }
  SUBCASE("Overlapping source regions") {
    auto fixture = original;
    fixture.image.regions.push_back(fixture.image.regions[0]);
    CHECK_FALSE(verify_module(fixture));
  }
  SUBCASE("Direct targets may be external") {
    const auto fixture = single(0x10007fff);
    CHECK(verify_module(fixture));
  }
  SUBCASE("Branches must depend on their delay slot") {
    auto fixture = single(0x1000ffff);
    fixture.source_spans[0].byte_count = 4;
    fixture.source_spans[0].digest =
        source_digest(std::span(fixture.image.bytes).first(4));
    CHECK_FALSE(verify_module(fixture));
  }
  SUBCASE("Branch cannot occur before the end of a block") {
    auto fixture = single(0x1000ffff);
    const auto nop = reemotion::ps2::decode_ee_word(0, 0x100004);
    REQUIRE(nop);
    const auto instruction = lift_instruction(*nop);
    REQUIRE(instruction);
    fixture.instructions.push_back(*instruction);
    fixture.blocks[0].instruction_count = 2;
    CHECK_FALSE(verify_module(fixture));
  }
  SUBCASE("Duplicate source PC and block ID") {
    auto fixture = original;
    fixture.instructions.push_back(fixture.instructions[0]);
    fixture.blocks.push_back({2, 1, 1, 0x100000, 0, 1});
    CHECK_FALSE(verify_module(fixture));
    fixture.blocks[1].id = 1;
    CHECK_FALSE(verify_module(fixture));
  }
  SUBCASE("Profile bindings are explicit caller inputs") {
    auto fixture = original;
    const ProfileBindings bindings{7, 11, 12, 13};
    fixture.id = 7;
    fixture.semantic_profile_id = 11;
    fixture.timing_profile_id = 12;
    fixture.image.id = 13;
    CHECK_FALSE(verify_module(fixture));
    CHECK(verify_module(fixture, bindings));
    const auto bytes = serialize_module(fixture, bindings);
    REQUIRE(bytes);
    CHECK(parse_module(*bytes, bindings));
  }
}

TEST_CASE(
    "Self-contained IR preserves data, zero-fill, permissions and padding") {
  auto module = single();
  module.image.regions[0].flags = 5;
  const std::array data{std::byte{'H'}, std::byte{'i'},  std::byte{0},
                        std::byte{'"'}, std::byte{'\\'}, std::byte{'\r'},
                        std::byte{'\n'}};
  module.image.bytes.insert(module.image.bytes.end(), data.begin(), data.end());
  module.image.regions.push_back({0x100100, 7, 8, 32, 6, 16, 0x100100});
  module.image.regions.push_back({0x100200, 0, 15, 16384, 6, 16, 0x100200});
  const auto bytes = serialize_module(module);
  REQUIRE(bytes);
  const auto original_image = module.image.bytes;
  module =
      Module{}; // No source image or original ELF is supplied to the parser.
  const auto parsed = parse_module(*bytes);
  REQUIRE(parsed);
  CHECK(parsed->image.bytes == original_image);
  REQUIRE(parsed->image.regions.size() == 3);
  CHECK(parsed->image.regions[0].flags == 5);
  CHECK(parsed->image.regions[1].byte_count == 7);
  CHECK(parsed->image.regions[1].memory_size == 32);
  CHECK(parsed->image.regions[1].physical_address == 0x100100);
  CHECK(parsed->image.regions[2].byte_count == 0);
  CHECK(parsed->image.regions[2].memory_size == 16384);
  CHECK(parsed->image.regions[2].alignment == 16);
  const auto text = format_module(*parsed);
  REQUIRE(text);
  CHECK(text->find("zero_fill=16384") != std::string::npos);
  CHECK(text->find(R"(bytes "Hi\x00\"\\\r\n")") != std::string::npos);
  auto damaged = *bytes;
  damaged.back() = std::byte{1}; // This module has one final alignment byte.
  CHECK_FALSE(parse_module(damaged));
  damaged = *bytes;
  damaged[static_cast<std::size_t>(get(damaged, 120, 8)) + 8] = std::byte{'X'};
  const auto corrupt_data = parse_module(damaged);
  REQUIRE_FALSE(corrupt_data);
  CHECK(corrupt_data.error().kind == IrErrorKind::source_mismatch);
}

TEST_CASE("Empty IR modules have canonical header-only encoding") {
  const Module module;
  const auto bytes = serialize_module(module);
  REQUIRE(bytes);
  CHECK(bytes->size() == 144);
  CHECK(get(*bytes, 56, 8) == 144);
  CHECK(get(*bytes, 64, 8) == 144);
  CHECK(get(*bytes, 72, 8) == 144);
  CHECK(parse_module(*bytes));
}

TEST_CASE("Real PS2DEV serial IR lifting and wire roundtrip") {
  const auto *path = std::getenv("REEMOTION_TEST_ELF");
  REQUIRE_MESSAGE((path != nullptr && *path != '\0'),
                  "REEMOTION_TEST_ELF is required");
  const auto elf = reemotion::aot::read_ps2_elf(path);
  REQUIRE(elf);
  const auto lifted = lift_elf(*elf);
  REQUIRE(lifted);
  CHECK(lifted->entry_pc == elf->header().entry);
  std::size_t expected_count = 0, source_bytes = 0;
  for (const auto &candidate : elf->code_candidates())
    expected_count += candidate.size / 4;
  for (const auto &program : elf->programs())
    if (program.type == 1)
      source_bytes += program.file_size;
  CHECK(lifted->instructions.size() == expected_count);
  CHECK(lifted->image.bytes.size() ==
        source_bytes); // No BSS/guest RAM allocation.
  std::set<O> found;
  bool entry_block = false;
  for (const auto &block : lifted->blocks) {
    entry_block |= block.first_guest_pc == lifted->entry_pc;
    const auto &last = lifted->instructions[block.first_instruction +
                                            block.instruction_count - 1];
    if (last.cost_key == 3)
      CHECK(block.source_span_count == 2);
  }
  std::size_t exits = 0;
  for (std::size_t i = 0; i < lifted->instructions.size(); ++i) {
    const auto &instruction = lifted->instructions[i];
    found.insert(instruction.opcode);
    if (instruction.opcode != O::SYSCALL)
      continue;
    ++exits;
    REQUIRE(i >= 2);
    CHECK(instruction.source_encoding == 0x0000000c);
    CHECK(instruction.cost_key == 4);
    CHECK(instruction.operands[0].value == 0);
    // Explicit KExit argument/selector setup, independent of symbol addresses.
    CHECK(lifted->instructions[i - 2].source_encoding ==
          0x00402025); // or a0,v0,zero
    CHECK(lifted->instructions[i - 1].source_encoding ==
          0x24030004); // addiu v1,zero,4
    CHECK(lifted->instructions[i - 2].guest_pc + 8U == instruction.guest_pc);
    CHECK(lifted->instructions[i - 1].guest_pc + 4U == instruction.guest_pc);
  }
  CHECK(exits == 1);
  CHECK(entry_block);
  CHECK(found.size() == 14);
  CHECK(found.contains(O::SYSCALL));
  const auto bytes = serialize_module(*lifted);
  REQUIRE(bytes);
  const auto parsed = parse_module(*bytes);
  REQUIRE(parsed);
  const auto repeated = serialize_module(*parsed);
  REQUIRE(repeated);
  CHECK(*repeated == *bytes);
}

TEST_CASE(
    "Guest-installed source descriptors require explicit wire 3.0 support") {
  auto module = single();
  const auto initial = module.image.bytes;
  module.image.bytes.insert(module.image.bytes.end(), initial.begin(),
                            initial.end());
  module.image.regions.push_back({0x80000000, 8, 8, 8, 7, 4, 0,
                                  SourceInstallation::guest_copy,
                                  module.entry_pc});
  module.required_features |= installed_source_feature;
  REQUIRE(verify_module(module));
  const auto bytes = serialize_module(module);
  REQUIRE(bytes);
  CHECK(get(*bytes, 10, 2) == 0);
  const auto parsed = parse_module(*bytes);
  REQUIRE(parsed);
  CHECK(parsed->image.regions[1].copy_source == module.entry_pc);
  CHECK(parsed->image.regions[1].installation ==
        SourceInstallation::guest_copy);
  const auto again = serialize_module(*parsed);
  REQUIRE(again);
  CHECK(*again == *bytes);
  for (const auto version : {1, 2}) {
    auto bad = *bytes;
    put(bad, 10, 2, version);
    CHECK_FALSE(parse_module(bad));
  }
  for (unsigned mutation = 0; mutation < 7; ++mutation) {
    auto bad = module;
    switch (mutation) {
    case 0:
      bad.required_features = 1;
      break;
    case 1:
      bad.image.regions[1].installation = static_cast<SourceInstallation>(2);
      break;
    case 2:
      bad.image.regions[1].copy_source += 4;
      break;
    case 3:
      ++bad.image.regions[1].memory_size;
      break;
    case 4:
      bad.image.bytes[8] ^= std::byte{1};
      break;
    case 5:
      bad.image.regions[0].copy_source = 1;
      break;
    case 6:
      bad.image.regions[1].copy_source = 0x80000000;
      break;
    }
    CAPTURE(mutation);
    CHECK_FALSE(verify_module(bad));
  }
  auto bad = *bytes;
  put(bad, 144 + 40 + 32, 4, 2);
  CHECK_FALSE(parse_module(bad));
}

TEST_CASE("SDL EE extension records round trip with their original operands") {
  for (auto word : {0x4100ffffU, 0x41017fffU, 0x70221800U, 0x70201804U,
                    0x70001830U, 0x0022fff4U}) {
    auto source = single(word);
    auto valid = verify_module(source);
    REQUIRE(valid);
    auto binary = serialize_module(source);
    REQUIRE(binary);
    auto parsed = parse_module(*binary);
    REQUIRE(parsed);
    auto repeated = serialize_module(*parsed);
    REQUIRE(repeated);
    CHECK(*repeated == *binary);
    CHECK(parsed->instructions[0].opcode == source.instructions[0].opcode);
    CHECK(parsed->instructions[0].operands == source.instructions[0].operands);
    CHECK(parsed->image.bytes == source.image.bytes);
    auto damaged = source;
    damaged.instructions[0].operands[0].value ^= 4;
    CHECK_FALSE(verify_module(damaged));
    auto text = format_module(*parsed);
    REQUIRE(text);
    CHECK(text->find(reemotion::ps2::ee_mnemonic(
              source.instructions[0].opcode)) != std::string::npos);
  }
}
