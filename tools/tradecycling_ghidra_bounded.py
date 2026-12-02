# Ghidra Jython post-script for read-only research on a raw AArch64 text import.
# Args: report_path, then name,start,end triples. Ranges must be established by
# the hash-gated unwind lookup; never use these values as callable game APIs.
from ghidra.app.cmd.disassemble import DisassembleCommand
from ghidra.app.decompiler import DecompInterface
from ghidra.program.model.address import AddressSet
from ghidra.program.model.symbol import SourceType
from java.io import FileWriter, PrintWriter

BASE = 0x6834d60
TEXT_END = 0x135d3f00

args = getScriptArgs()
if len(args) < 4 or (len(args) - 1) % 3:
    raise ValueError('expected report followed by name/start/end triples')

targets = []
for index in range(1, len(args), 3):
    name = args[index]
    start = int(args[index + 1], 0)
    end = int(args[index + 2], 0)
    if not name.replace('_', '').isalnum() or not (BASE <= start < end <= TEXT_END):
        raise ValueError('invalid name or range: ' + name)
    if start % 4 or end % 4:
        raise ValueError('unaligned range: ' + name)
    targets.append((name, start, end))

ordered = sorted(targets, key=lambda target: target[1])
for index in range(1, len(ordered)):
    if ordered[index - 1][2] > ordered[index][1]:
        raise ValueError('overlapping unwind ranges')

out = PrintWriter(FileWriter(args[0]))
interface = None
try:
    out.println('Bounded static decompilation; raw executable text only.')
    out.println('No data or relocations; signatures, flow and semantics may be incorrect.')
    out.println('Ranges are unwind entries, not proof of a safe function or ABI.')
    currentProgram.setImageBase(toAddr(BASE), True)
    if currentProgram.getMemory().getBlock(toAddr(BASE)) is None:
        raise RuntimeError('raw text rebase failed')

    functions = []
    for name, start, end in targets:
        out.println('\n=== %s 0x%x..0x%x ===' % (name, start, end))
        out.flush()
        try:
            address = toAddr(start)
            restricted = AddressSet(address, toAddr(end - 1))
            command = DisassembleCommand(address, restricted, True)
            if not command.applyTo(currentProgram, monitor):
                raise RuntimeError('bounded disassembly failed: ' + str(command.getStatusMsg()))
            fn = currentProgram.getFunctionManager().createFunction(
                'bounded_' + name, address, restricted, SourceType.USER_DEFINED)
            if fn is None:
                raise RuntimeError('function creation failed')
            functions.append((name, fn))
            out.println('CREATED')
        except Exception as exc:
            out.println('CREATE_ERROR: ' + str(exc))
            functions.append((name, None))
        out.flush()

    interface = DecompInterface()
    if not interface.openProgram(currentProgram):
        raise RuntimeError('decompiler could not open program')
    for name, fn in functions:
        out.println('\n=== DECOMPILE %s ===' % name)
        if fn is None:
            out.println('FAILED: function was not created')
        else:
            try:
                result = interface.decompileFunction(fn, 180, monitor)
                if not result.decompileCompleted() or result.getDecompiledFunction() is None:
                    out.println('FAILED: ' + str(result.getErrorMessage()))
                else:
                    out.println('SUCCESS')
                    out.println(result.getDecompiledFunction().getC())
            except Exception as exc:
                out.println('FAILED: ' + str(exc))
        out.flush()
except Exception as exc:
    out.println('SCRIPT_ERROR: ' + str(exc))
    raise
finally:
    if interface is not None:
        interface.dispose()
    out.close()
