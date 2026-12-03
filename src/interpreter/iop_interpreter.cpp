#include "reemotion/interpreter/iop_interpreter.hpp"
#include "iop_execution.h"
namespace reemotion::iop {
std::uint32_t execute_word(ReEmotionIopMachineV1 &machine,
                           ReEmotionIopCpuV1 &cpu, std::uint32_t word) {
  return reemotion_iop_execute_word_v1(&machine, &cpu, word);
}
} // namespace reemotion::iop
