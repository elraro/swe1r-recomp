# Runs after wasm2c on its swe1r-impl.h (cmake/WasmPort.cmake): an indirect call through a pointer
# of another function type no longer traps. wasm checks the exact type of every indirect call;
# the decompiled game calls some functions through pointers with a different parameter list (an
# extra argument, int for unsigned...), which the 32-bit builds simply call, as retail did. So
# does this build now: a mismatch is reported once per function on stderr (swe1r.log) and the
# call goes ahead. A null or out-of-range entry still traps.
#
# Usage: python patch_w2c.py <swe1r-impl.h>
import sys

path = sys.argv[1]
text = open(path, encoding='utf-8').read()
old = '''  if (!expected_type || !func_ref->func || !func_ref->func_type ||
      memcmp(expected_type, func_ref->func_type, sha256size) != 0) {
    // Type check failed. Raise Wasm trap.
    TRAP(CALL_INDIRECT);
    return false;
  }
  return true;'''
new = '''  if (!func_ref->func) {
    TRAP(CALL_INDIRECT);
    return false;
  }
  if (!expected_type || !func_ref->func_type ||
      memcmp(expected_type, func_ref->func_type, sha256size) != 0) {
    /* patch_w2c.py: call it anyway, as the native build does. */
    swrhost_indirect_type_mismatch(index);
  }
  return true;'''
if new in text:
    sys.exit(0)
if text.count(old) != 1:
    sys.exit('patch_w2c.py: %s does not hold the expected wasm2c type check; update the patch for this wasm2c' % path)
decl = 'W2C_COLD_FUNC static bool func_types_eq_slowpath('
if text.count(decl) != 1:
    sys.exit('patch_w2c.py: no func_types_eq_slowpath in %s' % path)
text = text.replace(old, new).replace(decl, 'void swrhost_indirect_type_mismatch(uint32_t index);\n' + decl)
open(path, 'w', encoding='utf-8').write(text)
