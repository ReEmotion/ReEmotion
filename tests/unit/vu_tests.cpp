#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "../homebrew/homebrew-vu0/flags/cases.hpp"
#include "../homebrew/homebrew-vu0/memory/cases.hpp"
#include "../homebrew/homebrew-vu0/q/cases.hpp"
#include "../homebrew/homebrew-vu0/random/cases.hpp"
#include "../homebrew/homebrew-vu0/upper/cases.hpp"
#include "reemotion/ps2/vu_block.hpp"
#include "vu_fixture.hpp"
#include <algorithm>
#include <tuple>
#include <xmmintrin.h>
using namespace reemotion::ps2;
using namespace reemotion::interpreter::vu;

TEST_CASE("An empty integer-load mask rejects before destination effects") {
  vu_test::Memory micro{}, data{};
  vu_test::pair(micro, 0, 0x08020800); // ILW vi2,(vi1), no selected lanes
  vu_test::pair(micro, 8, 0x80020bfe); // ILWR vi2,(vi1), no selected lanes
  vu_test::pair(micro, 16, 0x8000033c, 0x400002ff);
  vu_test::pair(micro, 24);
  ReEmotionVuStateV7 s{};
  s.vi[1] = 2;
  s.vi[2] = 0x55aa;
  auto r = vu_test::run(micro, data, s);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::unsupported);
  CHECK(s.vi[2] == 0x55aa);
  CHECK(s.vi_ready[2] == 0);
}

TEST_CASE("R encodings preserve masks raw sources and fixed fields") {
  struct Encoding {
    unsigned word, op, dst, src, mask, component;
    const char *text;
  };
  const Encoding cases[] = {
      {0x81bf043c, REEMOTION_VU_RNEXT, 31, 0, 13, 4, "rnext.xyw vf31, r"},
      {0x8143043d, REEMOTION_VU_RGET, 3, 0, 10, 4, "rget.xz vf3, r"},
      {0x8060fc3e, REEMOTION_VU_RINIT, 0, 31, 0, 3, "rinit r, vf31.w"},
      {0x80200c3f, REEMOTION_VU_RXOR, 0, 1, 0, 1, "rxor r, vf1.y"}};
  for (const auto &c : cases) {
    auto p = decode_vu_pair(c.word, 0x2ff, 0);
    REQUIRE(p);
    CHECK(p->lower.opcode == c.op);
    CHECK(p->lower.destination == c.dst);
    CHECK(p->lower.source == c.src);
    CHECK(p->lower.target == 0);
    CHECK(p->lower.mask == c.mask);
    CHECK(p->lower.component == c.component);
    CHECK(p->lower.immediate == 0);
    CHECK(format_vu_pair(*p) == std::string("nop | ") + c.text);
  }
  for (unsigned word : {0x80000c3du, 0x80000c3cu, 0x8001043eu, 0x8080043eu,
                        0x8001043fu, 0x8100043fu}) {
    auto p = decode_vu_pair(word, 0x2ff, 0);
    REQUIRE_FALSE(p);
    CHECK(p.error().kind == VuDecodeErrorKind::reserved_encoding);
  }
}

TEST_CASE("Fresh random fixture produces independent literal raw results") {
  auto micro = vu_test::micro("REEMOTION_TEST_VU0_RANDOM_BYTES");
  vu_test::Memory data{};
  for (unsigned c = 0; c < 4; ++c)
    vu_test::word(data, c * 4, vu_random_fixture::inputs[c]);
  ReEmotionVuStateV7 s{};
  auto r = vu_test::run(micro, data, s);
  REQUIRE(r);
  REQUIRE_MESSAGE(r->reason == ExitReason::completed, r->message);
  for (unsigned i = 0; i < vu_random_fixture::case_count; ++i)
    for (unsigned c = 0; c < 4; ++c) {
      INFO(vu_random_fixture::cases[i].name);
      CHECK(vu_test::word(data, (16 + i) * 16 + c * 4) ==
            vu_random_fixture::cases[i].expected[c]);
    }
  CHECK(s.scalar_r == 0x400000);
}

TEST_CASE("RNEXT feedback survives discarded results and resumable budgets") {
  vu_test::Memory micro{}, data{};
  // Each expected value is independent of the shared implementation. Taps4
  // and22 contribute XOR feedback; no sign/exponent participates in the seed.
  for (auto [seed, expected] : {std::pair{0u, 0u},
                                {1u, 2u},
                                {0x10u, 0x21u},
                                {0x400000u, 1u},
                                {0x400010u, 0x20u},
                                {0x7fffffu, 0x7ffffeu}}) {
    for (unsigned lower : {0x81e0043cu, 0x8003043cu, 0x81e3043cu}) {
      vu_test::pair(micro, 0, lower, 0x010000e8); // paired ADD.x VF3=0
      ReEmotionVuStateV7 s{};
      s.scalar_r = seed;
      s.vf[3][1] = 0x12345678;
      auto r = vu_test::run(micro, data, s, 1);
      REQUIRE(r);
      CHECK(r->reason == ExitReason::pair_limit);
      CHECK(s.scalar_r == expected);
      CHECK(s.vf[3][1] == 0x12345678);
      CHECK(s.vf[0][3] == 0x3f800000);
    }
  }
  vu_test::pair(micro, 0, 0x80000c3e); // RINIT VF1.x with pending source
  vu_test::pair(micro, 8, 0x81e3043c);
  vu_test::pair(micro, 16, 0x3e000000); // uncovered lower opcode
  ReEmotionVuStateV7 s{};
  s.vf[1][0] = 0xffc00010;
  s.vf_ready[1][0] = 3;
  auto r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(s.scalar_r == 0x400010);
  CHECK(s.vf_ready[1][0] == 0);
  r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(s.scalar_r == 0x20);
  CHECK(s.vf[3][0] == 0x3f800020);
  auto before = s;
  r = vu_test::run(micro, data, s);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::unsupported);
  CHECK(std::memcmp(&s, &before, sizeof s) == 0);
  for (bool reserved : {false, true}) {
    s = {};
    if (reserved)
      s.random_reserved[2] = 1;
    else
      s.scalar_r = 0x800000;
    before = s;
    r = vu_test::run(micro, data, s, 1);
    REQUIRE(r);
    CHECK(r->reason == ExitReason::failure);
    CHECK(std::memcmp(&s, &before, sizeof s) == 0);
  }
}

TEST_CASE("VU flag encodings preserve implicit VI01 and split immediates") {
  struct Encoding {
    unsigned word, op, dst, src, imm;
    const char *text;
  };
  const Encoding encodings[] = {
      {0x24000800, REEMOTION_VU_FCAND, 1, 0, 0x800, "fcand vi1, 0x800"},
      {0x20000abc, REEMOTION_VU_FCEQ, 1, 0, 0xabc, "fceq vi1, 0xabc"},
      {0x26fff543, REEMOTION_VU_FCOR, 1, 0, 0xfff543, "fcor vi1, 0xfff543"},
      {0x380f0000, REEMOTION_VU_FCGET, 15, 0, 0, "fcget vi15"},
      {0x22ffffff, REEMOTION_VU_FCSET, 0, 0, 0xffffff, "fcset 0xffffff"},
      {0x34027800, REEMOTION_VU_FMAND, 2, 15, 0, "fmand vi2, vi15"},
      {0x30027800, REEMOTION_VU_FMEQ, 2, 15, 0, "fmeq vi2, vi15"},
      {0x36027800, REEMOTION_VU_FMOR, 2, 15, 0, "fmor vi2, vi15"},
      {0x2c2207ff, REEMOTION_VU_FSAND, 2, 0, 0xfff, "fsand vi2, 0xfff"},
      {0x280200c3, REEMOTION_VU_FSEQ, 2, 0, 0xc3, "fseq vi2, 0xc3"},
      {0x2e220001, REEMOTION_VU_FSOR, 2, 0, 0x801, "fsor vi2, 0x801"},
      {0x2a2007c0, REEMOTION_VU_FSSET, 0, 0, 0xfc0, "fsset 0xfc0"}};
  for (auto e : encodings) {
    auto p = decode_vu_pair(e.word, 0x2ff, 0);
    REQUIRE(p);
    CHECK(p->lower.opcode == e.op);
    CHECK(p->lower.destination == e.dst);
    CHECK(p->lower.source == e.src);
    CHECK(static_cast<unsigned>(p->lower.immediate) == e.imm);
    CHECK(format_vu_pair(*p) == std::string("nop | ") + e.text);
  }
  auto clip = decode_vu_pair(0x8000033c, 0x01c209ff, 0);
  REQUIRE(clip);
  CHECK(clip->upper.opcode == REEMOTION_VU_CLIP);
  CHECK(clip->upper.source == 1);
  CHECK(clip->upper.target == 2);
  CHECK(clip->upper.destination == 0);
  CHECK(format_vu_pair(*clip) == "clipw.xyz vf1, vf2.w | nop");
  for (auto lo :
       {0x25000000u, 0x34200000u, 0x34100000u, 0x34000001u, 0x38000800u,
        0x2c400000u, 0x2c000800u, 0x2a010000u, 0x2a000001u}) {
    auto bad = decode_vu_pair(lo, 0x2ff, 0);
    REQUIRE_FALSE(bad);
    CHECK(bad.error().kind == VuDecodeErrorKind::reserved_encoding);
  }
  auto bad = decode_vu_pair(0x8000033c, 0x01e209ff, 0);
  REQUIRE_FALSE(bad);
  CHECK(bad.error().kind == VuDecodeErrorKind::reserved_encoding);
  auto unsupported = decode_vu_pair(0x32000000, 0x2ff, 0);
  REQUIRE_FALSE(unsupported);
  CHECK(unsupported.error().kind == VuDecodeErrorKind::unsupported_encoding);
}

TEST_CASE("Fresh flags fixture observes delayed results and branch bypass") {
  auto micro = vu_test::micro("REEMOTION_TEST_VU0_FLAGS_BYTES");
  vu_test::Memory data{};
  for (unsigned c = 0; c < 4; ++c)
    vu_test::word(data, c * 4, vu_flags_fixture::inputs[c]);
  ReEmotionVuStateV7 s{};
  auto r = vu_test::run(micro, data, s);
  REQUIRE(r);
  REQUIRE_MESSAGE(r->reason == ExitReason::completed, r->message);
  for (unsigned i = 0; i < vu_flags_fixture::case_count; ++i)
    for (unsigned c = 0; c < 4; ++c) {
      INFO(vu_flags_fixture::cases[i].name);
      CHECK(vu_test::word(data, (16 + i) * 16 + c * 4) ==
            vu_flags_fixture::cases[i].expected);
    }
  CHECK(s.flag_count == 0);
  CHECK(s.clip == 0x123);
}

TEST_CASE("Flag publication persists across budgets and rejected pairs") {
  vu_test::Memory micro{}, data{};
  vu_test::pair(micro, 0, 0x8000033c, 0x010208e8);  // ADD.x zeros
  vu_test::pair(micro, 8, 0x2c0207ff);              // FSAND VI2,0x7ff reads old
  vu_test::pair(micro, 16, 0x8000033c, 0x010208ec); // SUB.x zeros
  vu_test::pair(micro, 24, 0x2c0307ff); // capture before publication
  vu_test::pair(micro, 32, 0x2c0407ff); // capture after publication
  ReEmotionVuStateV7 s{};
  s.status = 0x20;
  auto r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(s.mac == 0);
  CHECK(s.status == 0x20);
  REQUIRE(s.flag_count == 1);
  CHECK(s.flag_pending[0][4] == 3);
  r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(s.vi[2] == 0x20);
  r = vu_test::run(micro, data, s, 2);
  REQUIRE(r);
  CHECK(s.vi[3] == 0x20); // reader captured before this pair's tick
  CHECK(s.mac == 8);
  CHECK(s.status == 0x61);
  CHECK(s.flag_count == 1);
  r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(s.vi[4] == 0x61);
  auto before = s;
  vu_test::pair(micro, 40, 0x3e000000); // uncovered lower opcode
  r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::unsupported);
  CHECK(std::memcmp(&s, &before, sizeof s) == 0);
}

TEST_CASE("CLIP accumulates issued history and preserves raw range ordering") {
  vu_test::Memory micro{}, data{};
  for (unsigned pc : {0u, 8u, 16u, 24u})
    vu_test::pair(micro, pc, 0x8000033c, 0x01c209ff);
  vu_test::pair(micro, 32, 0x22abcdef, 0x41c209ff); // E + paired FCSET
  vu_test::pair(micro, 40);
  ReEmotionVuStateV7 s{};
  s.vf[1][0] = 0x7f800000; // extended positive, never a host infinity
  s.vf[1][1] = 0xff800001;
  s.vf[1][2] = 1; // subnormal counts as zero
  s.vf[2][3] = 0x7f7fffff;
  auto r = vu_test::run(micro, data, s, 2);
  REQUIRE(r);
  CHECK(s.clip == 0);
  CHECK(s.clip_working == 0x249); // +x/-y, two 6-bit histories
  REQUIRE(s.flag_count == 2);
  r = vu_test::run(micro, data, s, 2);
  REQUIRE(r);
  CHECK(s.clip == 9);
  CHECK(s.clip_working == 0x249249);
  r = vu_test::run(micro, data, s);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::completed);
  CHECK(s.clip == 0xabcdef);
  CHECK(s.clip_working == 0xabcdef);
  CHECK(s.flag_count == 0);
  s = {};
  s.vf[1][0] = 1;
  s.vf[1][1] = 0x80000001;
  s.vf[1][2] = 0x00800000;
  s.vf[2][3] = 1;
  r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(s.clip_working == 0x10); // only normal z exceeds exponent-zero w
}

TEST_CASE(
    "Delayed setters preserve FDIV current flags and reject corrupt queues") {
  vu_test::Memory micro{}, data{};
  vu_test::pair(micro, 0, 0x2a000000); // FSSET0
  vu_test::pair(micro, 8);
  vu_test::pair(micro, 16);
  vu_test::pair(micro, 24);
  ReEmotionVuStateV7 s{};
  s.status = 0xfc0;
  s.q_ready = 4;
  s.q_pending = 0x3f800000;
  s.q_flags = 0x20;
  auto r = vu_test::run(micro, data, s, 4);
  REQUIRE(r);
  CHECK(s.status == 0x820); // setter first, simultaneous FDIV second
  CHECK(s.scalar_q == 0x3f800000);
  for (unsigned variant = 0; variant < 5; ++variant) {
    s = {};
    if (variant == 0)
      s.flag_count = 4;
    if (variant == 1)
      s.flag_pending[3][2] = 1;
    if (variant == 2)
      s.clip = 0x1000000;
    if (variant == 3)
      s.flag_reserved = 1;
    if (variant == 4) {
      s.flag_count = 1;
      s.flag_pending[0][3] = 1;
      s.flag_pending[0][4] = 4;
    }
    auto before = s;
    r = vu_test::run(micro, data, s, 1);
    REQUIRE(r);
    CHECK(r->reason == ExitReason::failure);
    CHECK(std::memcmp(&s, &before, sizeof s) == 0);
  }
}

TEST_CASE("VU Q and FDIV encodings retain independent scalar selectors") {
  struct Upper {
    unsigned raw, op;
    bool acc;
    const char *name;
  };
  const Upper upper[] = {{0x01e008e0, REEMOTION_VU_ADD, false, "addq"},
                         {0x01e008e4, REEMOTION_VU_SUB, false, "subq"},
                         {0x01e008dc, REEMOTION_VU_MUL, false, "mulq"},
                         {0x01e008e1, REEMOTION_VU_MADD, false, "maddq"},
                         {0x01e008e5, REEMOTION_VU_MSUB, false, "msubq"},
                         {0x01e00a3c, REEMOTION_VU_ADDA, true, "addaq"},
                         {0x01e00a7c, REEMOTION_VU_SUBA, true, "subaq"},
                         {0x01e009fc, REEMOTION_VU_MULA, true, "mulaq"},
                         {0x01e00a3d, REEMOTION_VU_MADDA, true, "maddaq"},
                         {0x01e00a7d, REEMOTION_VU_MSUBA, true, "msubaq"}};
  for (const auto &u : upper) {
    auto p = decode_vu_pair(0x8000033c, u.raw, 0);
    REQUIRE(p);
    CHECK(p->upper.opcode == u.op);
    CHECK(p->upper.component == REEMOTION_VU_COMPONENT_Q);
    CHECK(p->upper.target == 0);
    CHECK(p->upper.source == 1);
    CHECK(p->upper.destination == (u.acc ? 0 : 3));
    CHECK(format_vu_pair(*p) == std::string(u.name) + ".xyzw " +
                                    (u.acc ? "acc" : "vf3") + ", vf1, q | nop");
    auto bad = decode_vu_pair(0x8000033c, u.raw | 0x10000, 0);
    REQUIRE_FALSE(bad);
    CHECK(bad.error().kind == VuDecodeErrorKind::reserved_encoding);
  }
  for (auto [raw, op, text] :
       {std::tuple{0x81620bbcu, REEMOTION_VU_DIV, "div q, vf1.w, vf2.z"},
        std::tuple{0x810203bdu, REEMOTION_VU_SQRT, "sqrt q, vf2.z"},
        std::tuple{0x81620bbeu, REEMOTION_VU_RSQRT, "rsqrt q, vf1.w, vf2.z"},
        std::tuple{0x800003bfu, REEMOTION_VU_WAITQ, "waitq"}}) {
    auto p = decode_vu_pair(raw, 0x2ff, 0);
    REQUIRE(p);
    CHECK(p->lower.opcode == op);
    CHECK(p->lower.mask == 0);
    CHECK(p->lower.destination == 0);
    CHECK(format_vu_pair(*p) == std::string("nop | ") + text);
    if (op == REEMOTION_VU_DIV || op == REEMOTION_VU_RSQRT) {
      CHECK(p->lower.component == 3);
      CHECK(p->lower.immediate == 2);
    }
  }
  for (auto word : {0x80000bbdu, 0x802003bdu, 0x800103bfu, 0x802003bfu}) {
    auto bad = decode_vu_pair(word, 0x2ff, 0);
    REQUIRE_FALSE(bad);
    CHECK(bad.error().kind == VuDecodeErrorKind::reserved_encoding);
  }
}

TEST_CASE(
    "Fresh Q homebrew computes literal outputs without static discovery") {
  auto micro = vu_test::micro("REEMOTION_TEST_VU0_Q_BYTES");
  vu_test::Memory data{};
  for (unsigned q = 0; q < 3; ++q)
    for (unsigned c = 0; c < 4; ++c)
      vu_test::word(data, q * 16 + c * 4, vu_q_fixture::inputs[q][c]);
  ReEmotionVuStateV7 state{};
  auto r = vu_test::run(micro, data, state);
  REQUIRE(r);
  REQUIRE_MESSAGE(r->reason == ExitReason::completed, r->message);
  CHECK(r->retired == 149);
  CHECK(state.micro_pc ==
        1192); // the binary has eight trailing alignment bytes
  for (unsigned i = 0; i < vu_q_fixture::case_count; ++i) {
    INFO(vu_q_fixture::cases[i].name);
    for (unsigned c = 0; c < 4; ++c)
      CHECK(vu_test::word(data, (16 + i) * 16 + c * 4) ==
            vu_q_fixture::cases[i].expected[c]);
  }
  CHECK(state.scalar_q == 0xc0400000);
  CHECK(state.q_ready == 0);
}

TEST_CASE("Q reads do not wait and pending FDIV survives each pair boundary") {
  vu_test::Memory micro{}, data{};
  vu_test::pair(micro, 0, 0x80020bbc);             // DIV VF1x/VF2x ->3
  vu_test::pair(micro, 8, 0x8000033c, 0x010008dc); // MULq VF3x=old2
  for (unsigned pc = 16; pc < 56; pc += 8)
    vu_test::pair(micro, pc);
  vu_test::pair(micro, 56, 0x8000033c, 0x0100091c); // MULq VF4x=new3
  ReEmotionVuStateV7 s{};
  s.scalar_q = 0x40000000;
  s.vf[1][0] = 0x40c00000;
  s.vf[2][0] = 0x40000000;
  auto r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(s.scalar_q == 0x40000000);
  CHECK(s.q_pending == 0x40400000);
  CHECK(s.q_ready == 6);
  for (unsigned ready = 5; ready > 0; --ready) {
    r = vu_test::run(micro, data, s, 1);
    REQUIRE(r);
    CHECK(s.q_ready == ready);
    CHECK(s.scalar_q == 0x40000000);
  }
  CHECK(s.vf[3][0] == 0x41400000); // 6*old2
  r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(s.scalar_q == 0x40400000);
  CHECK(s.q_ready == 0);
  CHECK(s.q_pending == 0);
  r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(s.vf[4][0] == 0x41900000); // 6*new3
  CHECK(s.micro_pc == 64);
}

TEST_CASE(
    "FDIV resource and WAITQ stalls publish before paired upper capture") {
  for (auto lower : {0x800003bfu, 0x80020bbcu}) {
    vu_test::Memory micro{}, data{};
    vu_test::pair(micro, 0, lower, 0x010008dc);
    ReEmotionVuStateV7 s{};
    s.scalar_q = 0x40000000;
    s.q_pending = 0x40400000;
    s.q_ready = 5;
    s.q_flags = 0x20;
    s.vf[1][0] = 0x40c00000;
    s.vf[2][0] = 0x40000000;
    s.status = 0x401; // earlier sticky I and current Z survive Q publication
    auto r = vu_test::run(micro, data, s, 1);
    REQUIRE(r);
    CHECK(r->retired == 1); // internal resource waits never inflate retirement
    CHECK(s.vf[3][0] == 0x41900000);
    CHECK(s.scalar_q == 0x40400000);
    CHECK((s.status & 0xc30) == 0xc20);
    CHECK(s.q_ready == (lower == 0x800003bf ? 0 : 6));
  }
}

TEST_CASE("FDIV special results and D/I flags publish independently of FMAC") {
  struct Literal {
    unsigned opcode, a, b, result, flags;
  };
  const Literal cases[] = {
      {0x80020bbc, 0x40c00000, 0x40000000, 0x40400000, 0},
      {0x80020bbc, 0x3f800000, 0, 0x7f7fffff, 0x20},
      {0x80020bbc, 0xbf800000, 0, 0xff7fffff, 0x20},
      {0x80020bbc, 0, 0x80000000, 0xff7fffff, 0x10},
      {0x80020bbc, 0x00000001, 0x80000001, 0xff7fffff, 0x10},
      {0x80020bbc, 0x7f800001, 0x3f800000, 0x7f7fffff, 0},
      {0x800203bd, 0, 0xc0800000, 0x40000000, 0x10},
      {0x800203bd, 0, 0x80000000, 0, 0},
      {0x80020bbe, 0x41000000, 0x41800000, 0x40000000, 0},
      {0x80020bbe, 0x41000000, 0xc1800000, 0x40000000, 0x10},
      {0x80020bbe, 0x3f800000, 0x80000000, 0xff7fffff, 0x20},
      {0x80020bbe, 0, 0x80000000, 0x80000000, 0x30}};
  for (const auto &c : cases) {
    INFO(c.opcode, c.a, c.b);
    vu_test::Memory micro{}, data{};
    vu_test::pair(micro, 0, c.opcode);
    vu_test::pair(micro, 8, 0x800003bf);
    ReEmotionVuStateV7 s{};
    s.scalar_q = 0xabcdef01;
    s.vf[1][0] = c.a;
    s.vf[2][0] = c.b;
    s.mac = 0x1234;
    s.status = 0x455;
    auto r = vu_test::run(micro, data, s, 1);
    REQUIRE(r);
    CHECK(s.scalar_q == 0xabcdef01);
    CHECK(s.status == 0x455);
    CHECK(s.q_pending == c.result);
    CHECK(s.q_flags == c.flags);
    CHECK(s.q_ready == (c.opcode == 0x80020bbe ? 12 : 6));
    r = vu_test::run(micro, data, s, 1);
    REQUIRE(r);
    CHECK(s.scalar_q == c.result);
    CHECK(s.status == ((0x455 & ~0x30u) | c.flags | (c.flags << 6)));
    CHECK(s.mac == 0x1234);
    CHECK(s.q_pending == 0);
    CHECK(s.q_ready == 0);
    CHECK(s.q_flags == 0);
  }
}

TEST_CASE(
    "Q source waits capture old paired VF and failed pairs never publish") {
  vu_test::Memory micro{}, data{};
  vu_test::pair(micro, 0, 0x80020bbc,
                0x010109fd); // ABS VF1x | DIV oldVF1x/VF2x
  ReEmotionVuStateV7 s{};
  s.vf[1][0] = 0xc0c00000;
  s.vf[2][0] = 0x40000000;
  s.vf_ready[1][0] = 3;
  auto r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(s.vf[1][0] == 0x40c00000);
  CHECK(s.q_pending == 0xc0400000);
  CHECK(s.q_ready == 6);
  CHECK(s.vi_history_count == 4); // three source waits and one issued pair
  vu_test::pair(micro, 8, 0x800003bf, 0x400002ff);
  r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  // E accepts WAITQ as the E-bearing pair. Rejected external synchronization
  // cannot age Q, while a legal internal WAITQ in its slot completes it.
  CHECK(s.scalar_q == 0xc0400000);
  s.end_pending = 1;
  s.q_pending = 0x40000000;
  s.q_ready = 2;
  s.q_flags = 0x10;
  auto before = s;
  vu_test::pair(micro, 16, 0x800106bc); // XTOP is prohibited in an E slot.
  r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::unsupported);
  CHECK(std::memcmp(&s, &before, sizeof s) == 0);
  vu_test::pair(micro, 16, 0x800003bf);
  r = vu_test::run(micro, data, s, 1);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::completed);
  CHECK(s.scalar_q == 0x40000000);
  CHECK(s.q_ready == 0); // E completion drains pending Q
  CHECK((s.status & 0x410) == 0x410);
  for (auto [ready, pending, flags] :
       {std::tuple{13u, 0u, 0u}, std::tuple{0u, 1u, 0u},
        std::tuple{0u, 0u, 0x10u}, std::tuple{1u, 0u, 1u}}) {
    s = {};
    s.q_ready = ready;
    s.q_pending = pending;
    s.q_flags = flags;
    before = s;
    r = vu_test::run(micro, data, s, 1);
    REQUIRE(r);
    CHECK(r->reason == ExitReason::failure);
    CHECK(std::memcmp(&s, &before, sizeof s) == 0);
  }
}

TEST_CASE("VU upper selection conversion and outer encodings are canonical") {
  struct Literal {
    unsigned raw, op, dst, target;
    int shift;
    const char *text;
  };
  const Literal literals[] = {
      {0x01e309fd, REEMOTION_VU_ABS, 3, 0, 0, "abs.xyzw vf3, vf1"},
      {0x01e3097c, REEMOTION_VU_FTOI, 3, 0, 0, "ftoi0.xyzw vf3, vf1"},
      {0x01e3097d, REEMOTION_VU_FTOI, 3, 0, 4, "ftoi4.xyzw vf3, vf1"},
      {0x01e3097e, REEMOTION_VU_FTOI, 3, 0, 12, "ftoi12.xyzw vf3, vf1"},
      {0x01e3097f, REEMOTION_VU_FTOI, 3, 0, 15, "ftoi15.xyzw vf3, vf1"},
      {0x01e3093c, REEMOTION_VU_ITOF, 3, 0, 0, "itof0.xyzw vf3, vf1"},
      {0x01e3093d, REEMOTION_VU_ITOF, 3, 0, 4, "itof4.xyzw vf3, vf1"},
      {0x01e3093e, REEMOTION_VU_ITOF, 3, 0, 12, "itof12.xyzw vf3, vf1"},
      {0x01e3093f, REEMOTION_VU_ITOF, 3, 0, 15, "itof15.xyzw vf3, vf1"},
      {0x01e208eb, REEMOTION_VU_MAX, 3, 2, 0, "max.xyzw vf3, vf1, vf2"},
      {0x01e208ef, REEMOTION_VU_MINI, 3, 2, 0, "mini.xyzw vf3, vf1, vf2"},
      {0x01c20afe, REEMOTION_VU_OPMULA, 0, 2, 0, "opmula.xyz acc, vf1, vf2"},
      {0x01c208ee, REEMOTION_VU_OPMSUB, 3, 2, 0, "opmsub.xyz vf3, vf1, vf2"}};
  for (const auto &l : literals) {
    INFO(l.text);
    auto pair = decode_vu_pair(0x8000033c, l.raw, 0);
    REQUIRE(pair);
    CHECK(pair->raw_upper == l.raw);
    CHECK(pair->upper.opcode == l.op);
    CHECK(pair->upper.destination == l.dst);
    CHECK(pair->upper.source == 1);
    CHECK(pair->upper.target == l.target);
    CHECK(pair->upper.immediate == l.shift);
    CHECK(pair->upper.mask == (l.op >= REEMOTION_VU_OPMULA ? 14 : 15));
    CHECK(format_vu_pair(*pair) == std::string(l.text) + " | nop");
  }
  for (auto [raw, op] : {std::pair{0x01e208d0u, REEMOTION_VU_MAX},
                         std::pair{0x01e208d4u, REEMOTION_VU_MINI}})
    for (unsigned c = 0; c < 4; ++c) {
      auto pair = decode_vu_pair(0x8000033c, raw + c, 0);
      REQUIRE(pair);
      CHECK(pair->upper.opcode == op);
      CHECK(pair->upper.component == c);
      CHECK(pair->upper.target == 2);
    }
  for (auto raw : {0x01e008ddu, 0x01e008dfu}) {
    auto pair = decode_vu_pair(0x8000033c, raw, 0);
    REQUIRE(pair);
    CHECK(pair->upper.component == REEMOTION_VU_COMPONENT_I);
    CHECK(pair->upper.target == 0);
    auto invalid = decode_vu_pair(0x8000033c, raw | 0x10000, 0);
    REQUIRE_FALSE(invalid);
    CHECK(invalid.error().kind == VuDecodeErrorKind::reserved_encoding);
  }
  for (auto raw : {0x01e20afeu, 0x01e208eeu, 0x010208eeu}) {
    auto invalid = decode_vu_pair(0x8000033c, raw, 0);
    REQUIRE_FALSE(invalid);
    CHECK(invalid.error().kind == VuDecodeErrorKind::reserved_encoding);
  }
}

TEST_CASE("VU conversions bound exceptional inputs and preserve flags") {
  struct Vector {
    unsigned input, expected[4];
  };
  const Vector floats[] = {
      {0x3fc00000, {1, 24, 6144, 49152}},
      {0xbfc00000, {0xffffffff, 0xffffffe8, 0xffffe800, 0xffff4000}},
      {0x3f7fffff, {0, 15, 4095, 32767}},
      {0xbf7fffff, {0, 0xfffffff1, 0xfffff001, 0xffff8001}},
      {0x4effffff, {0x7fffff80, 0x7fffffff, 0x7fffffff, 0x7fffffff}},
      {0xceffffff, {0x80000080, 0x80000000, 0x80000000, 0x80000000}},
      {0x4f000000, {0x7fffffff, 0x7fffffff, 0x7fffffff, 0x7fffffff}},
      {0xcf000000, {0x80000000, 0x80000000, 0x80000000, 0x80000000}},
      {0x7f800000, {0x7fffffff, 0x7fffffff, 0x7fffffff, 0x7fffffff}},
      {0xffffffff, {0x80000000, 0x80000000, 0x80000000, 0x80000000}},
      {0x00000001, {0, 0, 0, 0}},
      {0x80000001, {0, 0, 0, 0}}};
  const Vector integers[] = {
      {0, {0, 0, 0, 0}},
      {0xffffffff, {0xbf800000, 0xbd800000, 0xb9800000, 0xb8000000}},
      {0x7fffffff, {0x4f000000, 0x4d000000, 0x49000000, 0x47800000}},
      {0x80000000, {0xcf000000, 0xcd000000, 0xc9000000, 0xc7800000}},
      {0x01000001, {0x4b800000, 0x49800000, 0x45800000, 0x44000000}}};
  for (auto vectors :
       {std::span<const Vector>(floats), std::span<const Vector>(integers)})
    for (const auto &v : vectors)
      for (unsigned c = 0; c < 4; ++c) {
        INFO(v.input, c);
        vu_test::Memory micro{}, data{};
        bool to_integer = vectors.data() == floats;
        vu_test::pair(micro, 0, 0x8000033c,
                      0x01030800 | (to_integer ? 0x17c : 0x13c) | c);
        ReEmotionVuStateV7 s{};
        s.vf[1][0] = v.input;
        s.vf[3][1] = 0xabcdef01;
        s.mac = 0xabcd;
        s.status = 0xabcdef;
        s.vf_ready[3][0] = 3; // write-only destination causes no source wait
        auto r = vu_test::run(micro, data, s, 1);
        REQUIRE(r);
        CHECK(r->reason == ExitReason::pair_limit);
        CHECK(r->retired == 1);
        CHECK(s.vf[3][0] == v.expected[c]);
        CHECK(s.vf[3][1] == 0xabcdef01);
        CHECK(s.mac == 0xabcd);
        CHECK(s.status == 0xabcdef);
        CHECK(s.vi_history_count == 1);
      }
}

TEST_CASE("VU raw upper selection and paired arbitration retain old sources") {
  for (auto [raw, expected] : {std::pair{0x010208abu, 0x7f800001u},
                               std::pair{0x010208afu, 0xff800001u},
                               std::pair{0x010209fdu, 0x7f800001u}}) {
    vu_test::Memory micro{}, data{};
    // MOVE.w writes the same VF as upper.x; whole-register upper priority wins.
    vu_test::pair(micro, 0, 0x8022033c, raw);
    ReEmotionVuStateV7 s{};
    s.vf[1][0] = 0xff800001;
    s.vf[2][0] = 0x7f800001;
    s.vf[2][3] = 0x12345678;
    s.mac = 0x5678;
    s.status = 0x1234;
    auto r = vu_test::run(micro, data, s, 1);
    REQUIRE(r);
    CHECK(s.vf[2][0] == expected);
    CHECK(s.vf[2][3] == 0x12345678);
    CHECK(s.mac == 0x5678);
    CHECK(s.status == 0x1234);
  }
  for (auto [raw, expected] :
       {std::pair{0x010208abu, 0u}, std::pair{0x010208afu, 0x80000000u}}) {
    vu_test::Memory micro{}, data{};
    vu_test::pair(micro, 0, 0x8000033c, raw);
    ReEmotionVuStateV7 s{};
    s.vf[1][0] = 0x80000000;
    auto r = vu_test::run(micro, data, s, 1);
    REQUIRE(r);
    CHECK(s.vf[2][0] == expected);
  }
}

TEST_CASE(
    "Fresh upper homebrew computes independently specified serial values") {
  auto micro = vu_test::micro("REEMOTION_TEST_VU0_UPPER_BYTES");
  vu_test::Memory data{};
  for (unsigned q = 0; q < 6; ++q)
    for (unsigned c = 0; c < 4; ++c)
      vu_test::word(data, q * 16 + c * 4, vu_upper_fixture::inputs[q][c]);
  ReEmotionVuStateV7 state{};
  auto r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::completed);
  CHECK(r->retired == 168);
  CHECK(state.micro_pc == 1344);
  for (unsigned i = 0; i < vu_upper_fixture::case_count; ++i) {
    INFO(vu_upper_fixture::cases[i].name);
    for (unsigned c = 0; c < 4; ++c)
      CHECK(vu_test::word(data, (16 + i) * 16 + c * 4) ==
            vu_upper_fixture::cases[i].expected[c]);
  }
  CHECK(state.acc[3] == 0x3f800000); // fixed xyz outer products preserve ACCw
}

TEST_CASE("VU integer and updating-memory encodings retain exact operands") {
  struct Literal {
    unsigned raw, op, destination, source, mask;
    int immediate;
    const char *text;
  };
  const Literal cases[] = {
      {0x13e317ff, REEMOTION_VU_ISUBIU, 3, 2, 15, 32767,
       "isubiu vi3, vi2, 32767"},
      {0x088317ff, REEMOTION_VU_ILW, 3, 2, 4, -1, "ilw.y vi3, -1(vi2)"},
      {0x0b431400, REEMOTION_VU_ISW, 3, 2, 10, -1024, "isw.xz vi3, -1024(vi2)"},
      {0x802313fe, REEMOTION_VU_ILWR, 3, 2, 1, 0, "ilwr.w vi3, (vi2)"},
      {0x814313ff, REEMOTION_VU_ISWR, 3, 2, 10, 0, "iswr.xz vi3, (vi2)"},
      {0x8183137c, REEMOTION_VU_LQI, 3, 2, 12, 0, "lqi.xy vf3, (vi2++)"},
      {0x80c21b7d, REEMOTION_VU_SQI, 3, 2, 6, 0, "sqi.yz vf3, (vi2++)"},
      {0x803f7b7e, REEMOTION_VU_LQD, 31, 15, 1, 0, "lqd.w vf31, (--vi15)"},
      {0x818ffb7f, REEMOTION_VU_SQD, 31, 15, 12, 0, "sqd.xy vf31, (--vi15)"}};
  for (const auto &c : cases) {
    INFO(c.text);
    auto p = decode_vu_pair(c.raw, 0x2ff, 0);
    REQUIRE(p);
    CHECK(p->raw_lower == c.raw);
    CHECK(p->lower.opcode == c.op);
    CHECK(p->lower.destination == c.destination);
    CHECK(p->lower.source == c.source);
    CHECK(p->lower.mask == c.mask);
    CHECK(p->lower.immediate == c.immediate);
    CHECK(format_vu_pair(*p) == std::string("nop | ") + c.text);
  }
  for (auto raw :
       {0x09008000u, 0x0b100000u, 0x801003feu, 0x800083ffu, 0x81e3837cu,
        0x81f01b7du, 0x81e3837eu, 0x81f01b7fu, 0x12100000u}) {
    auto invalid = decode_vu_pair(raw, 0x2ff, 0);
    REQUIRE_FALSE(invalid);
    CHECK(invalid.error().kind == VuDecodeErrorKind::reserved_encoding);
  }
  // Integer-load lane multiplicity is an execution limitation, not a fabricated
  // reserved encoding. The disassembler still retains the original mask.
  auto multi = decode_vu_pair(0x09810000, 0x2ff, 0);
  REQUIRE(multi);
  CHECK(multi->lower.mask == 12);
}

TEST_CASE(
    "Fresh VU memory microprogram prints independent integer and raw results") {
  auto micro = vu_test::micro("REEMOTION_TEST_VU0_MEMORY_BYTES");
  vu_test::Memory data{};
  for (unsigned q = 0; q < 3; ++q)
    for (unsigned c = 0; c < 4; ++c)
      vu_test::word(data, q * 16 + c * 4, vu_memory_fixture::inputs[q][c]);
  ReEmotionVuStateV7 state{};
  auto result = vu_test::run(micro, data, state);
  REQUIRE(result);
  CHECK(result->reason == ExitReason::completed);
  CHECK(result->retired == 252);
  CHECK(result->micro_pc == 2016);
  for (unsigned i = 0; i < vu_memory_fixture::case_count; ++i) {
    INFO(vu_memory_fixture::cases[i].name);
    for (unsigned c = 0; c < 4; ++c)
      CHECK(vu_test::word(data, (16 + i) * 16 + c * 4) ==
            vu_memory_fixture::cases[i].expected[c]);
  }
  std::array<bool, 9> seen{};
  for (unsigned pc = 0; pc < 2016; pc += 8) {
    auto pair = decode_vu_pair(std::span(micro).subspan(pc, 8), pc);
    REQUIRE(pair);
    if (pair->lower.opcode >= REEMOTION_VU_ISUBIU &&
        pair->lower.opcode <= REEMOTION_VU_SQD)
      seen[pair->lower.opcode - REEMOTION_VU_ISUBIU] = true;
  }
  CHECK(std::all_of(seen.begin(), seen.end(), [](bool b) { return b; }));
  CHECK(vu_test::word(micro, 40) == 0x09010000); // DVP's ILW.x vi1,0(vi00).
}

TEST_CASE(
    "Integer loads wait across boundaries and preserve atomic rejection") {
  vu_test::Memory micro{}, data{};
  vu_test::word(data, 4, 0xabcd8001);
  vu_test::pair(micro, 0, 0x08810000, 0x2ff); // ILW.y vi1,0(vi00)
  vu_test::pair(micro, 8, 0x81e30bfd, 0x2ff); // MFIR VF3,VI1
  vu_test::pair(micro, 16, 0x8000033c, 0x400002ff);
  vu_test::pair(micro, 24, 0x8000033c, 0x2ff);
  ReEmotionVuStateV7 state{};
  auto load = vu_test::run(micro, data, state, 1);
  REQUIRE(load);
  CHECK(load->reason == ExitReason::pair_limit);
  CHECK(state.vi[1] == 0x8001);
  CHECK(state.vi_ready[1] == 3);
  CHECK(state.vi_branch_ready[1] == 0);
  auto use = vu_test::run(micro, data, state, 1);
  REQUIRE(use);
  CHECK(use->retired == 1); // Availability advancement is not guest retirement.
  CHECK(state.vf[3][0] == 0xffff8001);
  CHECK(state.vi_ready[1] == 0);

  for (auto raw : {0x08010000u, 0x09810000u, 0x81e103feu}) {
    auto invalid = micro;
    vu_test::pair(invalid, 0, raw, 0x01e208e8); // Upper ADD must not commit.
    ReEmotionVuStateV7 current{};
    current.vf_ready[1][0] = 3;
    auto before = current;
    auto old_data = data;
    auto rejected = vu_test::run(invalid, data, current);
    REQUIRE(rejected);
    CHECK(rejected->reason == ExitReason::unsupported);
    CHECK(rejected->retired == 0);
    CHECK(std::memcmp(&current, &before, sizeof current) == 0);
    CHECK(data == old_data);
  }
  state = {};
  state.vi_ready[1] = 4;
  auto before = state;
  auto invalid = vu_test::run(micro, data, state);
  REQUIRE(invalid);
  CHECK(invalid->reason == ExitReason::failure);
  CHECK(std::memcmp(&state, &before, sizeof state) == 0);
}

TEST_CASE("Updating loads retain VI effects when upper wins the entire VF") {
  for (auto raw : {0x80830b7cu, 0x80830b7eu}) { // LQI/LQD.y VF3,VI1
    vu_test::Memory micro{}, data{};
    vu_test::word(data, 4, 0x12345678);
    vu_test::pair(micro, 0, raw, 0x010000e8); // ADD.x VF3,VF00,VF00
    ReEmotionVuStateV7 state{};
    state.vi[1] = raw == 0x80830b7c ? 0 : 1;
    state.vf[3][0] = 99;
    state.vf[3][1] = 77;
    auto result = vu_test::run(micro, data, state, 1);
    REQUIRE(result);
    CHECK(result->retired == 1);
    CHECK(state.vi[1] == (raw == 0x80830b7c ? 1 : 0));
    CHECK(state.vi_branch_ready[1] == 1);
    CHECK(state.vf[3][0] == 0);
    CHECK(state.vf[3][1] == 77);
  }
  for (auto raw : {0x80000b7cu, 0x80010b7du}) { // Empty LQI VF0 / SQI VF1
    vu_test::Memory micro{}, data{};
    vu_test::pair(micro, 0, raw, 0x2ff);
    auto before_data = data;
    ReEmotionVuStateV7 state{};
    state.vi[1] = 0xffff;
    auto result = vu_test::run(micro, data, state, 1);
    REQUIRE(result);
    CHECK(state.vi[1] == 0);
    CHECK(data == before_data);
  }
}

TEST_CASE("VU discovery tracks updated VI but loses memory-derived targets") {
  vu_test::Memory micro{};
  vu_test::pair(micro, 0, 0x1001000b, 0x2ff);  // VI1=11
  vu_test::pair(micro, 8, 0x12010803, 0x2ff);  // VI1-=3
  vu_test::pair(micro, 16, 0x81e30b7c, 0x2ff); // LQI increments VI1
  vu_test::pair(micro, 24, 0x81e11b7f, 0x2ff); // SQD decrements VI1
  vu_test::pair(micro, 32, 0x48000800, 0x2ff); // JR VI1 ->64
  vu_test::pair(micro, 40, 0x8000033c, 0x2ff);
  vu_test::pair(micro, 64, 0x8000033c, 0x400002ff);
  vu_test::pair(micro, 72, 0x8000033c, 0x2ff);
  auto graph = discover_vu_blocks(micro, 0);
  REQUIRE(graph);
  CHECK(graph->boundaries.empty());
  REQUIRE(graph->blocks.size() == 2);
  CHECK(graph->blocks[1].micro_pc == 64);
  vu_test::pair(micro, 24, 0x09010000, 0x2ff); // ILW replaces tracked VI1
  graph = discover_vu_blocks(micro, 0);
  REQUIRE(graph);
  REQUIRE_FALSE(graph->boundaries.empty());
  CHECK(graph->boundaries[0].message == "Unknown VI indirect target");
}

TEST_CASE(
    "VU1 register-window memory operations reject before all pair effects") {
  // The address bit is tested before wrapping into the VU0 backing. Neither a
  // VF-priority collision nor a pre-decrement may hide an unsupported access.
  for (auto raw :
       {0x01e30800u, 0x03e11800u, 0x09030800u, 0x0be30800u, 0x81030bfeu,
        0x81e30bffu, 0x81e30b7cu, 0x81e11b7du, 0x81e30b7eu, 0x81e11b7fu}) {
    vu_test::Memory micro{}, data{};
    vu_test::pair(micro, 0, raw, 0x01e208e8);
    ReEmotionVuStateV7 state{};
    state.vi[1] = 0x400 + ((raw & 0x7ff) == 0x37e || (raw & 0x7ff) == 0x37f);
    state.vf_ready[1][0] = 3;
    auto before = state;
    auto result = vu_test::run(micro, data, state);
    REQUIRE(result);
    CHECK(result->reason == ExitReason::unsupported);
    CHECK(result->retired == 0);
    CHECK(std::memcmp(&before, &state, sizeof state) == 0);
    CHECK(data == vu_test::Memory{});
  }
}

TEST_CASE(
    "VU literal instruction encodings retain typed operands and controls") {
  struct Encoding {
    unsigned lo, hi, opcode, dst, source, target, mask, component;
    int immediate;
    bool upper;
  };
  const Encoding encodings[] = {
      {0x8000033c, 0x01e208e8, REEMOTION_VU_ADD, 3, 1, 2, 15, 4, 0, true},
      {0x8000033c, 0x01e208ec, REEMOTION_VU_SUB, 3, 1, 2, 15, 4, 0, true},
      {0x8000033c, 0x01e208ea, REEMOTION_VU_MUL, 3, 1, 2, 15, 4, 0, true},
      {0x8000033c, 0x01e20abe, REEMOTION_VU_MULA, 0, 1, 2, 15, 4, 0, true},
      {0x8000033c, 0x01e20abd, REEMOTION_VU_MADDA, 0, 1, 2, 15, 4, 0, true},
      {0x8000033c, 0x01e208e9, REEMOTION_VU_MADD, 3, 1, 2, 15, 4, 0, true},
      {0x01e357ff, 0x2ff, REEMOTION_VU_LQ, 3, 10, 3, 15, 4, -1, false},
      {0x03ec0fff, 0x2ff, REEMOTION_VU_SQ, 1, 12, 12, 15, 4, -1, false},
      {0x81830b3c, 0x2ff, REEMOTION_VU_MOVE, 3, 1, 3, 12, 4, 0, false},
      {0x81e31b3d, 0x2ff, REEMOTION_VU_MR32, 3, 3, 3, 15, 4, 0, false},
      {0x81e34bfd, 0x2ff, REEMOTION_VU_MFIR, 3, 9, 3, 15, 4, 0, false},
      {0x802923fc, 0x2ff, REEMOTION_VU_MTIR, 9, 4, 9, 1, 1, 0, false},
      {0x800108b0, 0x2ff, REEMOTION_VU_IADD, 2, 1, 1, 0, 4, 0, false},
      {0x80070432, 0x2ff, REEMOTION_VU_IADDI, 7, 0, 7, 0, 4, -16, false},
      {0x11e107ff, 0x2ff, REEMOTION_VU_IADDIU, 1, 0, 1, 15, 4, 32767, false},
      {0x80010131, 0x2ff, REEMOTION_VU_ISUB, 4, 0, 1, 0, 4, 0, false},
      {0x80011174, 0x2ff, REEMOTION_VU_IAND, 5, 2, 1, 0, 4, 0, false},
      {0x800121b5, 0x2ff, REEMOTION_VU_IOR, 6, 4, 1, 0, 4, 0, false},
  };
  for (const auto &e : encodings) {
    auto decoded = decode_vu_pair(e.lo, e.hi, 0x80);
    REQUIRE(decoded);
    CHECK(decoded->raw_lower == e.lo);
    CHECK(decoded->raw_upper == e.hi);
    const auto &o = e.upper ? decoded->upper : decoded->lower;
    CHECK(o.opcode == e.opcode);
    CHECK(o.destination == e.dst);
    CHECK(o.source == e.source);
    CHECK(o.target == e.target);
    CHECK(o.mask == e.mask);
    CHECK(o.component == e.component);
    CHECK(o.immediate == e.immediate);
  }
  for (unsigned c = 0; c < 4; ++c)
    for (auto base : {0x01e208c0u, 0x01e208c4u, 0x01e208d8u}) {
      auto pair = decode_vu_pair(0x8000033c, base + c, 0);
      REQUIRE(pair);
      CHECK(pair->upper.component == c);
      CHECK(pair->upper.opcode == (base == 0x01e208c0   ? REEMOTION_VU_ADD
                                   : base == 0x01e208c4 ? REEMOTION_VU_SUB
                                                        : REEMOTION_VU_MUL));
    }
  auto e = decode_vu_pair(0x8000033c, 0x400002ff, 8);
  REQUIRE(e);
  CHECK(e->end());
  CHECK(format_vu_pair(*e) == "nop [E] | nop");
  auto text = decode_vu_pair(0x01e357ff, 0x2ff, 0);
  REQUIRE(text);
  CHECK(format_vu_pair(*text) == "nop | lq.xyzw vf3, -1(vi10)");
}

TEST_CASE(
    "VU decoding distinguishes incomplete reserved and unsupported pairs") {
  vu_test::Memory bytes{};
  vu_test::pair(bytes, 0, 0x8000033c, 0x2ff);
  auto decoded = decode_vu_pair(std::span(bytes).first(8), 0);
  REQUIRE(decoded);
  CHECK(decoded->lower.opcode == REEMOTION_VU_NOP);
  auto short_input = decode_vu_pair(std::span(bytes).first(7), 0);
  REQUIRE_FALSE(short_input);
  CHECK(short_input.error().kind == VuDecodeErrorKind::insufficient_input);
  auto pc = decode_vu_pair(0x8000033c, 0x2ff, 4);
  REQUIRE_FALSE(pc);
  CHECK(pc.error().kind == VuDecodeErrorKind::unaligned_pc);
  for (auto raw : {0x020002ffu, 0x00000affu}) {
    auto bad = decode_vu_pair(0x8000033c, raw, 0);
    REQUIRE_FALSE(bad);
    CHECK(bad.error().kind == VuDecodeErrorKind::reserved_encoding);
  }
  auto fixed = decode_vu_pair(0x80e923fc, 0x2ff, 0);
  REQUIRE_FALSE(fixed);
  CHECK(fixed.error().kind == VuDecodeErrorKind::reserved_encoding);
  auto unknown = decode_vu_pair(0x44000000, 0x2ff, 0);
  REQUIRE_FALSE(unknown);
  CHECK(unknown.error().kind == VuDecodeErrorKind::unsupported_encoding);
  auto immediate = decode_vu_pair(0, 0x800002ff, 0);
  REQUIRE(immediate);
  CHECK(immediate->lower.opcode == REEMOTION_VU_LOI);
  CHECK(immediate->lower.immediate == 0);
}

TEST_CASE(
    "Fresh arithmetic MicroMem executes independently with literal results") {
  auto micro = vu_test::micro("REEMOTION_TEST_VU0_ARITH_BYTES");
  auto data = vu_test::inputs();
  ReEmotionVuStateV7 state{};
  auto result = vu_test::run(micro, data, state);
  REQUIRE(result);
  CHECK(result->reason == ExitReason::completed);
  CHECK(result->retired == 470);
  CHECK(state.micro_pc == 3760);
  CHECK(state.end_pending == 2);
  CHECK(state.scalar_i == 0x40800000);
  vu_test::check_results(data);
  CHECK(state.acc[0] == 0x41200000);
  CHECK(state.acc[2] == 0x42280000);
  CHECK(state.vi[2] == 0xffff);
  CHECK(state.vi[4] == 0x8001);
  CHECK(state.vi[9] == 0x8001);
  CHECK(state.mac == 8); // final ADD.x writes zero
  CHECK((state.status & 15) == 1);
  // Alter a supported instruction in current MicroMem, then execute afresh.
  vu_test::word(micro, 0x64, 0x01e208ec);
  data = vu_test::inputs();
  state = {};
  auto changed = vu_test::run(micro, data, state);
  REQUIRE(changed);
  CHECK(changed->reason == ExitReason::completed);
  for (unsigned c = 0; c < 4; ++c)
    CHECK(vu_test::word(data, 256 + c * 4) == 0xc0800000);
}

TEST_CASE(
    "DVP assembled arithmetic bytes match independent encoding literals") {
  auto bytes = vu_test::micro("REEMOTION_TEST_VU0_ARITH_BYTES");
  const std::uint32_t literals[][3] = {
      {0, 0x01e10000, 0x2ff},          {0x60, 0x8000033c, 0x01e208e8},
      {0x88, 0x8000033c, 0x01e208ec},  {0xb0, 0x8000033c, 0x01e208ea},
      {0x2b8, 0x8000033c, 0x01820868}, {0x368, 0x81e30b3d, 0x2ff},
      {0x3b8, 0x8000033c, 0x01e20abe}, {0x400, 0x8000033c, 0x01e20abd},
      {0x468, 0x8000033c, 0x01e208e9}, {0x490, 0x11e107ff, 0x2ff},
      {0x4b0, 0x800108b0, 0x2ff},      {0x4f8, 0x80021072, 0x2ff},
      {0x588, 0x80010131, 0x2ff},      {0x5d0, 0x80011174, 0x2ff},
      {0x618, 0x800121b5, 0x2ff},      {0x6f0, 0x802923fc, 0x2ff},
      {0x710, 0x81e34bfd, 0x2ff},      {0x7e8, 0x01e357ff, 0x2ff},
      {0x878, 0x03ec0fff, 0x2ff},      {0x8a8, 0x81e50b3c, 0x01e208e8},
      {0xa20, 0x01e10000, 0x2ff},      {0xa38, 0x40000000, 0x800002ff},
      {0xa40, 0x8000033c, 0x01e008e2}, {0xa50, 0x8000033c, 0x01e008e6},
      {0xa60, 0x8000033c, 0x01e008de}, {0xa78, 0x8000033c, 0x01e008e3},
      {0xa88, 0x8000033c, 0x01e008e7}, {0xa98, 0x8000033c, 0x01e00a3e},
      {0xab0, 0x8000033c, 0x01e00a7e}, {0xac8, 0x8000033c, 0x01e009fe},
      {0xae8, 0x8000033c, 0x01e00a3f}, {0xb08, 0x8000033c, 0x01e00a7f},
      {0xb20, 0x8000033c, 0x01e20abc}, {0xb38, 0x8000033c, 0x01e20afc},
      {0xb58, 0x8000033c, 0x01e208ed}, {0xb70, 0x8000033c, 0x01e20afd},
      {0xe68, 0x40800000, 0x81e008e2}, {0xea0, 0x8000033c, 0x400002ff},
      {0xea8, 0x8000033c, 0x2ff}};
  for (const auto &e : literals) {
    CHECK(vu_test::word(bytes, e[0]) == e[1]);
    CHECK(vu_test::word(bytes, e[0] + 4) == e[2]);
  }
  for (unsigned lane = 0; lane < 4; ++lane) {
    CHECK(vu_test::word(bytes, 0xb94 + lane * 24) == 0x01e208c8 + lane);
    CHECK(vu_test::word(bytes, 0xbf4 + lane * 24) == 0x01e208cc + lane);
    CHECK(vu_test::word(bytes, 0xc4c + lane * 24) == 0x01e2083c + lane);
    CHECK(vu_test::word(bytes, 0xcac + lane * 24) == 0x01e2087c + lane);
    CHECK(vu_test::word(bytes, 0xd0c + lane * 24) == 0x01e209bc + lane);
    CHECK(vu_test::word(bytes, 0xd74 + lane * 32) == 0x01e208bc + lane);
    CHECK(vu_test::word(bytes, 0xdf4 + lane * 32) == 0x01e208fc + lane);
    CHECK(vu_test::word(bytes, 0xdc + lane * 40) == 0x01e208c0 + lane);
    CHECK(vu_test::word(bytes, 0x17c + lane * 40) == 0x01e208c4 + lane);
    CHECK(vu_test::word(bytes, 0x21c + lane * 40) == 0x01e208d8 + lane);
  }
}

TEST_CASE("Padded execution resumes PairLimit and retires E slot once") {
  auto micro = vu_test::micro("REEMOTION_TEST_VU0_ARITH_BYTES");
  auto data = vu_test::inputs();
  ReEmotionVuStateV7 state{};
  std::uint64_t retired = 0;
  while (state.end_pending != 2) {
    auto r = vu_test::run(micro, data, state, 1);
    REQUIRE(r);
    retired += r->retired;
    CHECK((r->reason == ExitReason::pair_limit ||
           r->reason == ExitReason::completed));
  }
  CHECK(retired == 470);
  vu_test::check_results(data);
  auto done = vu_test::run(micro, data, state);
  REQUIRE(done);
  CHECK(done->retired == 0);
}

TEST_CASE("VU unsupported pair leaves current state and DataMem unchanged") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 state{};
  for (auto pair :
       {std::pair{0x8000033cu, 0x100002ffu}, std::pair{0x44000000u, 0x2ffu}}) {
    vu_test::pair(micro, 0, pair.first, pair.second);
    auto before = state;
    auto memory = data;
    auto r = vu_test::run(micro, data, state);
    REQUIRE(r);
    CHECK(r->reason == ExitReason::unsupported);
    CHECK(r->retired == 0);
    CHECK(std::memcmp(&state, &before, sizeof state) == 0);
    CHECK(data == memory);
  }
  vu_test::pair(micro, 0, 0x8000033c, 0x01e208e8);
  state.vf_ready[1][0] = 4; // invalid availability, not a stall
  auto before = state;
  auto r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::failure);
  CHECK(std::memcmp(&state, &before, sizeof state) == 0);
  state = {};
  vu_test::pair(micro, 0, 0x8000033c, 0x400002ff);
  vu_test::pair(micro, 8, 0x03e00b01, 0x2ff); // SQ is prohibited in E's slot.
  r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->retired == 1);
  CHECK(state.micro_pc == 8);
  CHECK(state.end_pending == 1);
  before = state;
  r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->retired == 0);
  CHECK(std::memcmp(&state, &before, sizeof state) == 0);
  state = {};
  state.micro_pc = 4088;
  vu_test::pair(micro, 4088, 0x8000033c, 0x2ff);
  r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::unsupported);
  CHECK(r->retired == 1);
  CHECK(state.micro_pc == 4096);
}

TEST_CASE(
    "VU paired issue captures both inputs and arbitrates whole VF writes") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 initial{};
  for (unsigned c = 0; c < 4; ++c) {
    initial.vf[1][c] = 0x3f800000; // 1
    initial.vf[2][c] = 0x40a00000; // 5
    initial.vf[3][c] = 0x12348001;
  }
  for (auto lower :
       {0x81e50b3cu, 0x03e01800u, 0x80091bfcu, 0x81e1133cu, 0x01e10000u}) {
    auto state = initial;
    data = {};
    vu_test::word(data, 0, 0xdeadbeef);
    vu_test::pair(micro, 0, lower, 0x01e208e8); // ADD VF3,VF1,VF2
    auto result = vu_test::run(micro, data, state, 1);
    REQUIRE(result);
    REQUIRE(result->reason == ExitReason::pair_limit);
    CHECK(result->retired == 1);
    CHECK(state.vf[3][0] == 0x40c00000); // 6
    if (lower == 0x81e50b3c)
      CHECK(state.vf[5][0] == 0x3f800000);
    if (lower == 0x03e01800)
      CHECK(vu_test::word(data, 0) == 0x12348001);
    if (lower == 0x80091bfc)
      CHECK(state.vi[9] == 0x8001);
    if (lower == 0x81e1133c)
      CHECK(state.vf[1][0] == 0x40a00000);
    if (lower == 0x01e10000)
      CHECK(state.vf[1][0] == 0xdeadbeef);
  }
  // The lower MOVE loses its entire result despite disjoint xy/zw masks.
  auto state = initial;
  vu_test::pair(micro, 0, 0x8063133c, 0x018208e8);
  auto result = vu_test::run(micro, data, state, 1);
  REQUIRE(result);
  CHECK(result->retired == 1);
  CHECK(state.vf[3][0] == 0x40c00000);
  CHECK(state.vf[3][2] == 0x12348001);
  CHECK(state.vf_ready[3][2] == 0);

  // A lower source wait ages both issue units without extra retirement.
  state = initial;
  state.vf_ready[4][0] = 1;
  state.vf_ready[31][0] = 3;
  auto before = state;
  auto before_data = data;
  vu_test::pair(micro, 0, 0x81e5233c, 0x01e208e8); // MOVE VF5,VF4
  result = vu_test::run(micro, data, state, 1);
  REQUIRE(result);
  CHECK(result->reason == ExitReason::pair_limit);
  CHECK(result->retired == 1);
  CHECK(state.vf[3][0] == 0x40c00000);
  CHECK(state.vf[5][0] == before.vf[4][0]);
  CHECK(state.vf_ready[31][0] == 1);
  CHECK(data == before_data);
}

TEST_CASE(
    "VU arithmetic can share a branch pair and resume its captured slot") {
  vu_test::Memory micro{}, data{};
  vu_test::pair(micro, 0, 0x40000001, 0x01e208e8); // ADD | B to16
  vu_test::pair(micro, 8, 0x800108b0, 0x2ff);      // slot: IADD VI2,VI1,VI1
  vu_test::pair(micro, 16, 0x8000033c, 0x400002ff);
  vu_test::pair(micro, 24, 0x8000033c, 0x2ff);
  auto block = build_vu_block(micro, 0);
  REQUIRE(block);
  CHECK(block->pairs.size() == 2);
  ReEmotionVuStateV7 state{};
  state.vf[1][0] = 0x3f800000;
  state.vf[2][0] = 0x40a00000;
  state.vi[1] = 7;
  auto result = vu_test::run(micro, data, state, 1);
  REQUIRE(result);
  CHECK(result->reason == ExitReason::pair_limit);
  CHECK(state.vf[3][0] == 0x40c00000);
  CHECK(state.branch_pending == 1);
  CHECK(state.branch_target == 16);
  result = vu_test::run(micro, data, state);
  REQUIRE(result);
  CHECK(result->reason == ExitReason::completed);
  CHECK(result->retired == 3);
  CHECK(state.vi[2] == 14);
}

TEST_CASE(
    "VU source waits honor masks and broadcasts without extra retirement") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 state{};
  state.vf[1][0] = 0x3f800000;
  state.vf[2][2] = 0x40a00000;
  state.vf_ready[1][0] = 1;
  state.vf_ready[2][2] = 3;
  state.vf_ready[31][3] = 3;
  vu_test::pair(micro, 0, 0x8000033c, 0x010208c2); // ADDz.x
  auto result = vu_test::run(micro, data, state, 1);
  REQUIRE(result);
  CHECK(result->reason == ExitReason::pair_limit);
  CHECK(result->retired == 1);
  CHECK(state.micro_pc == 8);
  CHECK(state.vf[3][0] == 0x40c00000);
  CHECK(state.vf_ready[31][3] == 0);
  CHECK(state.vf_ready[3][0] == 3);

  state = {};
  state.vf[1][0] = 0x3f800000;
  state.vf[2][0] = 0x40a00000;
  state.vf_ready[1][3] = 3; // unselected source, must not stall ADD.x
  state.vf_ready[3][0] = 3; // overwritten destination is not a source
  vu_test::pair(micro, 0, 0x8000033c, 0x010208e8);
  result = vu_test::run(micro, data, state, 1);
  REQUIRE(result);
  CHECK(result->retired == 1);
  CHECK(state.vf_ready[1][3] == 2);
  CHECK(state.vf[3][0] == 0x40c00000);

  // A lower load overwrites its destination without waiting on that register.
  state = {};
  state.vf_ready[3][0] = state.vf_ready[31][0] = 3;
  vu_test::word(data, 0, 0xdeadbeef);
  vu_test::pair(micro, 0, 0x01e30000, 0x2ff); // LQ VF3,0(VI0)
  result = vu_test::run(micro, data, state, 1);
  REQUIRE(result);
  CHECK(state.vf[3][0] == 0xdeadbeef);
  CHECK(state.vf_ready[31][0] == 2);
}

TEST_CASE("VU ACC forwarding permits consecutive multiply-add pairs") {
  vu_test::Memory micro{}, data{};
  vu_test::pair(micro, 0, 0x8000033c, 0x01e20abe);  // MULA
  vu_test::pair(micro, 8, 0x8000033c, 0x01e20abd);  // MADDA
  vu_test::pair(micro, 16, 0x8000033c, 0x01e208e9); // MADD VF3
  ReEmotionVuStateV7 state{};
  state.vf[1][0] = 0x3f800000;
  state.vf[2][0] = 0x40a00000;
  auto result = vu_test::run(micro, data, state, 3);
  REQUIRE(result);
  CHECK(result->reason == ExitReason::pair_limit);
  CHECK(result->retired == 3);
  CHECK(state.acc[0] == 0x41200000);   // 10
  CHECK(state.vf[3][0] == 0x41700000); // 15
  state = {};
  state.vf[1][0] = 0x3f800000;
  state.vf[2][0] = state.acc[0] = 0x40a00000;
  state.acc_ready[0] = state.vf_ready[31][0] = 3;
  state.micro_pc = 16;
  result = vu_test::run(micro, data, state, 1);
  REQUIRE(result);
  CHECK(state.vf[3][0] == 0x41200000);
  CHECK(state.vf_ready[31][0] == 2); // ACC introduced no artificial wait
}

TEST_CASE(
    "Experimental VU saturation flags and separate multiply-add rounding") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 state{};
  vu_test::pair(micro, 0, 0x8000033c, 0x01e208ea); // MUL VF3,VF1,VF2
  state.vf[1][0] = 0x7f800000;
  state.vf[2][0] = 0x40000000;
  state.vf[1][1] = 0xff800001;
  state.vf[2][1] = 0x40000000;
  state.vf[1][2] = 0x00800000;
  state.vf[2][2] = 0x3f000000;
  state.vf[1][3] = 1;
  state.vf[2][3] = 0xbf800000;
  state.status = 0x30;
  unsigned saved = _mm_getcsr();
  _mm_setcsr(0xffc0);
  unsigned caller = _mm_getcsr();
  auto r = vu_test::run(micro, data, state, 1);
  CHECK(_mm_getcsr() == caller);
  _mm_setcsr(saved);
  REQUIRE(r);
  CHECK(state.vf[3][0] == 0x7f7fffff);
  CHECK(state.vf[3][1] == 0xff7fffff);
  CHECK(state.vf[3][2] == 0);
  CHECK(state.vf[3][3] == 0x80000000);
  CHECK(state.mac == 0);
  CHECK(state.status == 0x30);
  for (unsigned pc : {8u, 16u, 24u})
    vu_test::pair(micro, pc);
  r = vu_test::run(micro, data, state, 3);
  REQUIRE(r);
  CHECK(state.mac == 0xc243);
  CHECK(state.status == 0x3ff);
  // Product zero is sticky; a nonzero final sum does not set current Z.
  state = {};
  state.acc[0] = 0x3f800000;
  vu_test::pair(micro, 0, 0x8000033c, 0x010208e9); // MADD.x
  r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  CHECK(state.vf[3][0] == 0x3f800000);
  CHECK(state.mac == 0);
  CHECK(state.status == 0);
  r = vu_test::run(micro, data, state, 3);
  REQUIRE(r);
  CHECK(state.status == 0x40);
  // A fused operation differs: (1+2^-23)^2 + -(1+2^-22) rounds to zero in two
  // steps.
  state = {};
  state.vf[1][0] = state.vf[2][0] = 0x3f800001;
  state.acc[0] = 0xbf800002;
  r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  CHECK(state.vf[3][0] == 0);
}

TEST_CASE("Existing vector-add smoke remains executable without discovery") {
  auto micro = vu_test::micro("REEMOTION_TEST_VU0_BYTES");
  auto data = vu_test::inputs();
  ReEmotionVuStateV7 state{};
  auto r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::completed);
  CHECK(r->retired == 12);
  for (unsigned c = 0; c < 4; ++c)
    CHECK(vu_test::word(data, 32 + c * 4) == vu_fixture::cases[0].expected[c]);
}

TEST_CASE(
    "Resolved dependency and later failure preserve effects without replay") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 state{};
  state.vf[1][0] = 0x3f800000;
  state.vf[2][0] = 0x40000000;
  vu_test::pair(micro, 0, 0x8000033c, 0x010208e8); // ADD.x VF3
  vu_test::pair(micro, 8, 0x81e31b3c,
                0x2ff);                        // MOVE waits for the ADD result
  vu_test::pair(micro, 16, 0x44000000, 0x2ff); // unsupported lower
  auto r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::unsupported);
  CHECK(r->retired == 2);
  CHECK(state.vf[3][0] == 0x40400000);
  CHECK(state.micro_pc == 16);
  CHECK(state.vf_ready[3][0] == 3);
  auto before = state;
  r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->retired == 0);
  CHECK(std::memcmp(&state, &before, sizeof state) == 0);
  vu_test::pair(micro, 16, 0x8000033c, 0x020002ff); // reserved upper field
  r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::failure);
  CHECK(r->retired == 0);
  CHECK(std::memcmp(&state, &before, sizeof state) == 0);
  auto bad = execute(std::span(micro).first(8), data, state);
  REQUIRE_FALSE(bad);
  bad = execute(micro, micro, state);
  REQUIRE_FALSE(bad);
}

TEST_CASE("VU control encodings and fixed fields are independently specified") {
  struct Literal {
    unsigned raw, opcode, source, target, dest;
    int imm;
  };
  const Literal literals[] = {{0x400007ff, REEMOTION_VU_B, 0, 0, 0, -1},
                              {0x42050003, REEMOTION_VU_BAL, 0, 5, 5, 3},
                              {0x50020801, REEMOTION_VU_IBEQ, 1, 2, 0, 1},
                              {0x52020801, REEMOTION_VU_IBNE, 1, 2, 0, 1},
                              {0x58000801, REEMOTION_VU_IBLTZ, 1, 0, 0, 1},
                              {0x5a000801, REEMOTION_VU_IBGTZ, 1, 0, 0, 1},
                              {0x5c000801, REEMOTION_VU_IBLEZ, 1, 0, 0, 1},
                              {0x5e000801, REEMOTION_VU_IBGEZ, 1, 0, 0, 1},
                              {0x48002800, REEMOTION_VU_JR, 5, 0, 0, 0},
                              {0x4a052800, REEMOTION_VU_JALR, 5, 5, 5, 0}};
  for (const auto &l : literals) {
    auto p = decode_vu_pair(l.raw, 0x2ff, 0);
    REQUIRE(p);
    CHECK(p->lower.opcode == l.opcode);
    CHECK(p->lower.source == l.source);
    CHECK(p->lower.target == l.target);
    CHECK(p->lower.destination == l.dest);
    CHECK(p->lower.immediate == l.imm);
  }
  for (auto word : {0x40200000u, 0x40000800u, 0x42000800u, 0x48002801u,
                    0x48012800u, 0x58010800u, 0x50028000u}) {
    auto p = decode_vu_pair(word, 0x2ff, 0);
    REQUIRE_FALSE(p);
    CHECK(p.error().kind == VuDecodeErrorKind::reserved_encoding);
  }
}

TEST_CASE(
    "VU branches capture targets and can stop before and resume their slots") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 state{};
  vu_test::pair(micro, 0, 0x4a052800, 0x2ff); // JALR vi5,vi5
  vu_test::pair(micro, 8, 0x10050000, 0x2ff); // slot overwrites vi5
  vu_test::pair(micro, 80, 0x8000033c, 0x400002ff);
  vu_test::pair(micro, 88, 0x8000033c, 0x2ff);
  state.vi[5] = 10;
  auto r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::pair_limit);
  CHECK(state.micro_pc == 8);
  CHECK(state.branch_pending == 1);
  CHECK(state.branch_target == 80);
  CHECK(state.vi[5] == 2);
  r = execute_block(micro, data, state);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::next);
  CHECK(r->retired == 1);
  CHECK(state.micro_pc == 80);
  CHECK(state.vi[5] == 0);
  CHECK(state.branch_pending == 0);
  CHECK(state.branch_pc == 0);
  CHECK(state.branch_target == 0);
  r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::completed);
  CHECK(r->retired == 2);
  // Adjacent conditional control uses the pre-write VI value (zero), so it
  // captures the untaken successor without rejecting or undoing the write.
  micro = {};
  state = {};
  vu_test::pair(micro, 0, 0x10010001, 0x2ff);
  vu_test::pair(micro, 8, 0x5a000803, 0x2ff);  // IBGTZ vi1,40
  vu_test::pair(micro, 16, 0x10010007, 0x2ff); // slot changes vi1 again
  r = vu_test::run(micro, data, state, 2);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::pair_limit);
  CHECK(state.branch_pending == 1);
  CHECK(state.branch_target == 24);
  CHECK(state.vi[1] == 1);
  r = execute_block(micro, data, state);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::next);
  CHECK(state.micro_pc == 24);
  CHECK(state.vi[1] == 7);
}

#include "../homebrew/homebrew-vu0/control/cases.hpp"
TEST_CASE("VU block discovery follows post-E routines and keeps ordinary slot "
          "entries") {
  vu_test::Memory micro{};
  vu_test::pair(micro, 0, 0x42050009, 0x2ff); // BAL vi5,80
  vu_test::pair(micro, 8, 0x8000033c, 0x2ff);
  vu_test::pair(micro, 16, 0x8000033c, 0x400002ff);
  vu_test::pair(micro, 24, 0x8000033c, 0x2ff);
  vu_test::pair(micro, 80, 0x48002800, 0x2ff);
  vu_test::pair(micro, 88, 0x8000033c, 0x2ff);
  auto graph = discover_vu_blocks(micro, 0);
  REQUIRE(graph);
  CHECK(graph->blocks.size() == 3);
  CHECK(graph->blocks[0].bytes.size() == 16);
  CHECK(graph->blocks[2].micro_pc == 80);
  unsigned leader = 16;
  auto slot = build_vu_block(micro, 8, std::span(&leader, 1));
  REQUIRE(slot);
  CHECK(slot->bytes.size() == 8);
  CHECK(slot->terminator == VuTerminator::next);
  auto changed = micro;
  changed[89] = std::byte{1};
  auto block = build_vu_block(changed, 0);
  REQUIRE(block);
  CHECK(block->crc32c == graph->blocks[0].crc32c); // unrelated bytes excluded
}
TEST_CASE("Fresh VU control homebrew interpreter prints independently "
          "specified results") {
  auto micro = vu_test::micro("REEMOTION_TEST_VU0_CONTROL_BYTES");
  vu_test::Memory data{};
  ReEmotionVuStateV7 state{};
  auto result = vu_test::run(micro, data, state, 10000);
  REQUIRE(result);
  REQUIRE_MESSAGE(result->reason == ExitReason::completed, result->message);
  for (unsigned i = 0; i < vu_control_fixture::case_count; ++i)
    for (unsigned c = 0; c < 4; ++c) {
      CHECK(vu_test::word(data, (16 + i * 2) * 16 + c * 4) ==
            vu_control_fixture::cases[i].marker);
      CHECK(vu_test::word(data, (17 + i * 2) * 16 + c * 4) ==
            vu_control_fixture::cases[i].slot);
    }
}

TEST_CASE(
    "VU rejected control combinations retain only previously committed pairs") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 state{};
  for (auto slot :
       {std::pair{0x40000000u, 0x2ffu}, std::pair{0x8000033cu, 0x400002ffu}}) {
    state = {};
    vu_test::pair(micro, 0, 0x40000001, 0x2ff);
    vu_test::pair(micro, 8, slot.first, slot.second);
    CHECK_FALSE(build_vu_block(micro, 0));
    auto first = execute_block(micro, data, state, {1});
    REQUIRE(first);
    CHECK(first->retired == 1);
    CHECK(state.branch_pending == 1);
    auto before = state;
    auto memory = data;
    auto rejected = execute_block(micro, data, state);
    REQUIRE(rejected);
    CHECK(rejected->reason == ExitReason::unsupported);
    CHECK(rejected->retired == 0);
    CHECK(std::memcmp(&state, &before, sizeof state) == 0);
    CHECK(data == memory);
  }
  state = {};
  vu_test::pair(micro, 0, 0x40000001, 0x400002ff);
  auto rejected = execute_block(micro, data, state);
  REQUIRE(rejected);
  CHECK(rejected->reason == ExitReason::unsupported);
  CHECK(rejected->retired == 0);
  CHECK(state.micro_pc == 0);
  // A selected backwards target that would wrap MicroMem cannot commit.
  vu_test::pair(micro, 0, 0x400007fe, 0x2ff);
  rejected = execute_block(micro, data, state);
  REQUIRE(rejected);
  CHECK(rejected->reason == ExitReason::unsupported);
  CHECK(rejected->retired == 0);
  CHECK(state.branch_pending == 0);
  state.micro_pc = 4088;
  vu_test::pair(micro, 4088, 0x40000000, 0x2ff);
  rejected = execute_block(micro, data, state);
  REQUIRE(rejected);
  CHECK(rejected->retired == 0);
  CHECK(state.micro_pc == 4088);
}
TEST_CASE("VU slots with ordinary incoming edges form independently executable "
          "blocks") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 state{};
  vu_test::pair(micro, 0, 0x40000000, 0x2ff); // B targets its own slot at8.
  vu_test::pair(micro, 8, 0x8000033c, 0x2ff);
  vu_test::pair(micro, 16, 0x8000033c, 0x400002ff);
  vu_test::pair(micro, 24, 0x8000033c, 0x2ff);
  auto graph = discover_vu_blocks(micro, 0);
  REQUIRE(graph);
  REQUIRE(graph->blocks.size() == 2);
  CHECK(graph->blocks[0].bytes.size() == 16);
  CHECK(graph->blocks[1].micro_pc == 8);
  auto branch = execute_block(micro, data, state);
  REQUIRE(branch);
  CHECK(branch->reason == ExitReason::next);
  CHECK(branch->retired == 2);
  CHECK(state.micro_pc == 8);
  CHECK(state.branch_pending == 0);
  auto ordinary = execute_block(micro, data, state);
  REQUIRE(ordinary);
  CHECK(ordinary->reason == ExitReason::completed);
  CHECK(ordinary->retired == 3);
}

TEST_CASE("Conditional VI history is bounded and survives block boundaries") {
  vu_test::Memory micro{}, data{};
  // Each literal branch distinguishes the old value from the latest value.
  struct Case {
    unsigned branch, prior, current, other;
    bool taken;
  };
  const Case cases[] = {
      {0x50020803, 7, 8, 7, true},      {0x52020803, 7, 8, 7, false},
      {0x58000803, 0xffff, 1, 0, true}, {0x5a000803, 1, 0, 0, true},
      {0x5c000803, 0, 1, 0, true},      {0x5e000803, 0xffff, 0, 0, false}};
  for (auto c : cases) {
    CAPTURE(c.branch);
    ReEmotionVuStateV7 state{};
    state.vi[1] = c.prior;
    state.vi[2] = c.other;
    state.vf[1][0] = c.current;
    vu_test::pair(micro, 0, 0x80010bfc, 0x2ff); // MTIR vi1,VF1.x
    vu_test::pair(micro, 8, c.branch, 0x2ff);
    vu_test::pair(micro, 16, 0x8000033c, 0x2ff);
    unsigned leader = 8;
    auto prefix = execute_block(micro, data, state, {0, std::span(&leader, 1)});
    REQUIRE(prefix);
    CHECK(prefix->reason == ExitReason::next);
    CHECK(state.vi_history_count == 1);
    CHECK(state.vi_history[0][1] == c.prior);
    auto branch = execute_block(micro, data, state, {1});
    REQUIRE(branch);
    CHECK(branch->reason == ExitReason::pair_limit);
    CHECK(state.branch_target == (c.taken ? 40 : 24));
    CHECK(state.vi[1] == c.current);
  }
  // Equality must also read the target VI's old value.
  ReEmotionVuStateV7 state{};
  state.vi[1] = state.vi[2] = 7;
  vu_test::pair(micro, 0, 0x10020008, 0x2ff);
  vu_test::pair(micro, 8, 0x50020803, 0x2ff);
  auto branch = vu_test::run(micro, data, state, 2);
  REQUIRE(branch);
  CHECK(state.branch_target == 40);
  for (unsigned writes = 1; writes <= 6; ++writes) {
    CAPTURE(writes);
    state = {};
    micro = {};
    for (unsigned i = 0; i < writes; ++i)
      vu_test::pair(micro, i * 8, 0x10010801, 0x2ff); // IADDIU vi1,vi1,1
    const unsigned pc = writes * 8, old = writes > 4 ? writes - 4 : 0;
    state.vi[2] = old;
    vu_test::pair(micro, pc, 0x50020803, 0x2ff);
    auto result = vu_test::run(micro, data, state, writes + 1);
    REQUIRE(result);
    CHECK(state.vi[1] == writes);
    CHECK(state.branch_target == pc + 32);
    CHECK(state.branch_pending == 1);
  }
}

TEST_CASE(
    "Source waits resolve VI observation while indirect control forwards") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 state{};
  state.vi[1] = 1;
  vu_test::pair(micro, 0, 0x10010000, 0x2ff);
  // Without a wait IBGTZ observes old1; a paired dependent ADD supplies the
  // interval, so it sees latest0. Other source-ready lanes do not participate.
  vu_test::pair(micro, 8, 0x5a000803, 0x010208e8); // ADD.x VF3,VF1,VF2
  auto first = vu_test::run(micro, data, state, 1);
  REQUIRE(first);
  state.vf_ready[1][0] = 2;
  auto branch = vu_test::run(micro, data, state, 1);
  REQUIRE(branch);
  CHECK(state.branch_target == 24);
  CHECK(branch->retired == 1);
  state = {};
  state.vi[1] = 1;
  first = vu_test::run(micro, data, state, 1);
  REQUIRE(first);
  state.vf_ready[1][1] = 3; // unselected lane cannot resolve the delay
  branch = vu_test::run(micro, data, state, 1);
  REQUIRE(branch);
  CHECK(state.branch_target == 40);
  state = {};
  vu_test::pair(micro, 0, 0x1005000a, 0x2ff);
  vu_test::pair(micro, 8, 0x4a052800, 0x2ff); // JALR vi5,vi5
  auto indirect = vu_test::run(micro, data, state, 2);
  REQUIRE(indirect);
  CHECK(state.branch_target == 80);
  CHECK(state.vi[5] == 3);
  CHECK(state.vi_branch_ready[5] == 0); // link bypass is not a delayed VI write
}

TEST_CASE(
    "VI history validation and rejected targets have no current effects") {
  vu_test::Memory micro{}, data{};
  vu_test::pair(micro, 0, 0x8000033c, 0x2ff);
  for (unsigned bad = 0; bad < 5; ++bad) {
    ReEmotionVuStateV7 state{};
    if (bad == 0)
      state.vi_history_count = 5;
    if (bad == 1)
      state.vi_history_cursor = 4;
    if (bad == 2)
      state.history_reserved[1] = 1;
    if (bad == 3)
      state.vi_history[3][0] = 1;
    if (bad == 4)
      state.vi_branch_ready[1] = 1;
    auto before = state;
    auto result = vu_test::run(micro, data, state, 1);
    REQUIRE(result);
    CHECK(result->reason == ExitReason::failure);
    CHECK(result->retired == 0);
    CHECK(std::memcmp(&state, &before, sizeof state) == 0);
  }
  ReEmotionVuStateV7 state{};
  state.vi[1] = 1;
  vu_test::pair(micro, 0, 0x10010000, 0x2ff);
  vu_test::pair(micro, 8, 0x5a000ffc, 0x2ff); // old1 selects a negative target
  auto result = vu_test::run(micro, data, state, 1);
  REQUIRE(result);
  auto before = state;
  result = vu_test::run(micro, data, state, 1);
  REQUIRE(result);
  CHECK(result->reason == ExitReason::unsupported);
  CHECK(result->retired == 0);
  CHECK(std::memcmp(&state, &before, sizeof state) == 0);
}

TEST_CASE("FMAC vector accumulator broadcast and scalar-I encoding coverage") {
  struct Literal {
    unsigned raw, op, component;
    bool acc;
  };
  const Literal literals[] = {{0x01e20abc, REEMOTION_VU_ADDA, 4, true},
                              {0x01e20afc, REEMOTION_VU_SUBA, 4, true},
                              {0x01e208ed, REEMOTION_VU_MSUB, 4, false},
                              {0x01e20afd, REEMOTION_VU_MSUBA, 4, true},
                              {0x01e008e2, REEMOTION_VU_ADD, 5, false},
                              {0x01e008e6, REEMOTION_VU_SUB, 5, false},
                              {0x01e008de, REEMOTION_VU_MUL, 5, false},
                              {0x01e008e3, REEMOTION_VU_MADD, 5, false},
                              {0x01e008e7, REEMOTION_VU_MSUB, 5, false},
                              {0x01e00a3e, REEMOTION_VU_ADDA, 5, true},
                              {0x01e00a7e, REEMOTION_VU_SUBA, 5, true},
                              {0x01e009fe, REEMOTION_VU_MULA, 5, true},
                              {0x01e00a3f, REEMOTION_VU_MADDA, 5, true},
                              {0x01e00a7f, REEMOTION_VU_MSUBA, 5, true}};
  for (auto c : literals) {
    CAPTURE(c.raw);
    auto p = decode_vu_pair(0x8000033c, c.raw, 0);
    REQUIRE(p);
    CHECK(p->upper.opcode == c.op);
    CHECK(p->upper.destination == (c.acc ? 0 : 3));
    CHECK(p->upper.source == 1);
    CHECK(p->upper.target == (c.component == 5 ? 0 : 2));
    CHECK(p->upper.component == c.component);
    CHECK(p->upper.mask == 15);
    if (c.component == 5) {
      auto fixed = decode_vu_pair(0x8000033c, c.raw | 0x10000, 0);
      REQUIRE_FALSE(fixed);
      CHECK(fixed.error().kind == VuDecodeErrorKind::reserved_encoding);
    }
  }
  for (unsigned lane = 0; lane < 4; ++lane)
    for (auto c : {Literal{0x01e208c8, REEMOTION_VU_MADD, lane, false},
                   Literal{0x01e208cc, REEMOTION_VU_MSUB, lane, false},
                   Literal{0x01e2083c, REEMOTION_VU_ADDA, lane, true},
                   Literal{0x01e2087c, REEMOTION_VU_SUBA, lane, true},
                   Literal{0x01e209bc, REEMOTION_VU_MULA, lane, true},
                   Literal{0x01e208bc, REEMOTION_VU_MADDA, lane, true},
                   Literal{0x01e208fc, REEMOTION_VU_MSUBA, lane, true}}) {
      auto p = decode_vu_pair(0x8000033c, c.raw + lane, 0);
      REQUIRE(p);
      CHECK(p->upper.opcode == c.op);
      CHECK(p->upper.destination == (c.acc ? 0 : 3));
      CHECK(p->upper.source == 1);
      CHECK(p->upper.target == 2);
      CHECK(p->upper.component == lane);
      CHECK(p->upper.mask == 15);
    }
  auto text = decode_vu_pair(0x40000000, 0x81e008e2, 0);
  REQUIRE(text);
  CHECK(format_vu_pair(*text) == "addi.xyzw vf3, vf1, i [I] | loi 0x40000000");
  text = decode_vu_pair(0x8000033c, 0x01e2083f, 0);
  REQUIRE(text);
  CHECK(format_vu_pair(*text) == "addaw.xyzw acc, vf1, vf2 | nop");
}

TEST_CASE("I pairs preserve raw data and expose it only after upper capture") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 state{};
  state.scalar_i = 0x40000000; // 2
  state.vf[1][0] = 0x3f800000;
  vu_test::pair(micro, 0, 0x40800000, 0x810008e2); // ADDi.x | LOI4
  vu_test::pair(micro, 8, 0x8000033c, 0x010008e2); // ADDi.x sees4
  auto r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  CHECK(r->retired == 1);
  CHECK(state.vf[3][0] == 0x40400000); // 3, not5
  CHECK(state.scalar_i == 0x40800000);
  r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  CHECK(state.vf[3][0] == 0x40a00000); // 5
  // Every lower bit pattern is data under I, including branch/reserved words.
  for (unsigned raw : {0u, 0x80000000u, 1u, 0x7f800000u, 0xff800001u,
                       0xffffffffu, 0x40000001u}) {
    CAPTURE(raw);
    auto p = decode_vu_pair(raw, 0x800002ff, 0);
    REQUIRE(p);
    CHECK(p->lower.opcode == REEMOTION_VU_LOI);
    CHECK(static_cast<unsigned>(p->lower.immediate) == raw);
    CHECK(p->raw_lower == raw);
    state = {};
    vu_test::pair(micro, 0, raw, 0x800002ff);
    vu_test::pair(micro, 8, 0x8000033c, 0x010000de); // MULi.x VF3,VF00
    r = vu_test::run(micro, data, state, 2);
    REQUIRE(r);
    CHECK(state.scalar_i == raw); // arithmetic cannot rewrite raw I storage
    CHECK(state.branch_pending == 0);
    CHECK(state.vi[1] == 0);
  }
  state = {};
  vu_test::pair(micro, 0, 0x7f800000, 0x800002ff);
  vu_test::pair(micro, 8, 0x8000033c, 0x010008de); // MULi.x VF3,VF1
  state.vf[1][0] = 0x3f800000;
  r = vu_test::run(micro, data, state, 2);
  REQUIRE(r);
  CHECK(state.vf[3][0] == 0x7f7fffff);
  CHECK(state.scalar_i == 0x7f800000);
}

TEST_CASE("I writes retire atomically in branch slots and survive completion") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 state{};
  state.scalar_i = 0x40000000;
  state.vf[1][0] = 0x3f800000;
  vu_test::pair(micro, 0, 0x40000003, 0x2ff); // B32
  vu_test::pair(micro, 8, 0x40800000, 0x810008e2);
  vu_test::pair(micro, 32, 0x8000033c, 0x410008e2); // E | ADDi.x
  vu_test::pair(micro, 40, 0x8000033c, 0x2ff);
  auto r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  CHECK(state.scalar_i == 0x40000000);
  r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  CHECK(state.micro_pc == 32);
  CHECK(state.vf[3][0] == 0x40400000);
  CHECK(state.scalar_i == 0x40800000);
  r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::completed);
  CHECK(state.vf[3][0] == 0x40a00000);
  CHECK(state.scalar_i == 0x40800000);
  // Unsupported paired upper/control forms cannot load I.
  for (unsigned bad : {0x820002ffu, 0x880002ffu, 0x80000830u}) {
    state = {};
    state.scalar_i = 0x3f800000;
    vu_test::pair(micro, 0, 0x7f800000, bad);
    auto before = state;
    r = vu_test::run(micro, data, state, 1);
    REQUIRE(r);
    CHECK(r->retired == 0);
    CHECK(std::memcmp(&state, &before, sizeof state) == 0);
  }
  state = {};
  vu_test::pair(micro, 0, 0x8000033c, 0x400002ff);
  vu_test::pair(micro, 8, 0x7f800000,
                0x800002ff); // A legal I write in the E delay pair.
  r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  auto before = state;
  r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::completed);
  CHECK(r->retired == 1);
  CHECK(state.end_pending == 2);
  CHECK(state.scalar_i == 0x7f800000);
  state = {};
  state.scalar_reserved[2] = 1;
  before = state;
  r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::failure);
  CHECK(std::memcmp(&state, &before, sizeof state) == 0);
}

TEST_CASE(
    "E delay pairs compute and resume without accepting memory or controls") {
  vu_test::Memory micro{}, data{};
  vu_test::pair(micro, 0, 0x8000033c, 0x400002ff);
  // Both issued halves matter: ADD.x VF3,VF1,VF2 and IADDIU VI1,VI0,7.
  vu_test::pair(micro, 8, 0x10010007, 0x010208e8);
  ReEmotionVuStateV7 state{};
  state.vf[1][0] = 0x3f800000;
  state.vf[2][0] = 0x40000000;
  auto result = vu_test::run(micro, data, state, 1);
  REQUIRE(result);
  CHECK(result->reason == ExitReason::pair_limit);
  CHECK(state.end_pending == 1);
  CHECK(state.micro_pc == 8);
  CHECK(state.vi[1] == 0);
  result = vu_test::run(micro, data, state, 1);
  REQUIRE(result);
  CHECK(result->reason == ExitReason::completed);
  CHECK(result->retired == 1);
  CHECK(state.micro_pc == 16);
  CHECK(state.vf[3][0] == 0x40400000);
  CHECK(state.vi[1] == 7);
  CHECK(state.flag_count == 0);
  CHECK(state.vf_ready[3][0] == 0);
  const auto completed = state;
  result = vu_test::run(micro, data, state);
  REQUIRE(result);
  CHECK(result->retired == 0);
  CHECK(std::memcmp(&state, &completed, sizeof state) == 0);
  auto graph = discover_vu_blocks(micro, 0);
  REQUIRE(graph);
  CHECK(graph->boundaries.empty());
  REQUIRE(graph->blocks.size() == 1);
  CHECK(graph->blocks[0].bytes.size() == 16);

  // Literal encodings cover each prohibited memory family, including empty
  // masks. A legal paired ADD must not commit or age any source on rejection.
  for (auto lower :
       {0x01e20800u, 0x03e00b01u, 0x088317ffu, 0x0b431400u, 0x802313feu,
        0x814313ffu, 0x8183137cu, 0x80c21b7du, 0x803f7b7eu, 0x818ffb7fu,
        0x80000b7cu, 0x80010b7du, 0x40000000u, 0x800106bcu, 0x800206bdu}) {
    CAPTURE(lower);
    vu_test::pair(micro, 8, lower, 0x010208e8);
    state = {};
    auto accepted = vu_test::run(micro, data, state, 1);
    REQUIRE(accepted);
    state.vf[1][0] = 0x3f800000;
    state.vf_ready[1][0] = 3;
    const auto before = state;
    const auto before_data = data;
    auto rejected = vu_test::run(micro, data, state);
    REQUIRE(rejected);
    CHECK(rejected->reason == ExitReason::unsupported);
    CHECK(rejected->retired == 0);
    CHECK(std::memcmp(&state, &before, sizeof state) == 0);
    CHECK(data == before_data);
    CHECK_FALSE(build_vu_block(micro, 0));
  }
}

TEST_CASE("New ACC operations preserve masks and share lower VF writeback") {
  vu_test::Memory micro{}, data{};
  ReEmotionVuStateV7 state{};
  for (unsigned c = 0; c < 4; ++c) {
    state.vf[1][c] = 0x3f800000;
    state.vf[2][c] = 0x40a00000;
    state.acc[c] = 0x41200000;
    state.vf[3][c] = 0x12340000 + c;
  }
  vu_test::pair(micro, 0, 0x81e3133c, 0x01420afc); // SUBA.xz + MOVE VF3,VF2
  auto r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  CHECK(state.acc[0] == 0xc0800000);
  CHECK(state.acc[1] == 0x41200000);
  CHECK(state.acc[2] == 0xc0800000);
  CHECK(state.acc[3] == 0x41200000);
  CHECK(state.vf[3][0] == 0x40a00000);
  CHECK(state.mac == 0); // flag result is still pending
  for (unsigned pc : {8u, 16u, 24u})
    vu_test::pair(micro, pc);
  r = vu_test::run(micro, data, state, 3);
  REQUIRE(r);
  CHECK(state.mac == 0xa0); // x/z negative, other lane flags clear
  state = {};
  state.acc[0] = 0x3f800002;
  state.vf[1][0] = state.vf[2][0] = 0x3f800001;
  vu_test::pair(micro, 0, 0x8000033c, 0x010208ed); // MSUB.x, separately rounded
  r = vu_test::run(micro, data, state, 1);
  REQUIRE(r);
  CHECK(state.vf[3][0] == 0); // FMA would expose the negative residual
}
