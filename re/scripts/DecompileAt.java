// Decompiles functions at given addresses, creating them first when the analysis missed them
// (code reached only through a jump table or a function pointer). Read-only use:
//   LIBCOD1_ADDRS="30026bb0 ..." LIBCOD1_OUT=dir analyzeHeadless re/ghidra libcod1/mp11 -process cgame_mp_x86.dll \
//     -noanalysis -readOnly -scriptPath re/scripts -postScript DecompileAt.java
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import java.io.File;
import java.io.PrintWriter;

public class DecompileAt extends GhidraScript {
	@Override
	public void run() throws Exception {
		String out = System.getenv("LIBCOD1_OUT");
		DecompInterface d = new DecompInterface();
		d.openProgram(currentProgram);
		for (String a : System.getenv("LIBCOD1_ADDRS").trim().split("\\s+")) {
			Address addr = toAddr(Long.parseLong(a, 16));
			Function f = getFunctionAt(addr);
			if (f == null) {
				disassemble(addr);
				new CreateFunctionCmd(addr).applyTo(currentProgram, monitor);
				f = getFunctionAt(addr);
			}
			if (f == null) {
				println("no function at " + a);
				continue;
			}
			DecompileResults r = d.decompileFunction(f, 120, monitor);
			try (PrintWriter w = new PrintWriter(new File(out, a + ".c"))) {
				w.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "// failed: " + r.getErrorMessage());
			}
		}
	}
}
