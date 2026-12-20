// Writes every function's decompilation to re/export/<folder>/<program>/<addr>_<name>.c
// plus functions.tsv (addr, name, size, callers). Run as a headless post-script.
//@category libcod1

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import java.io.File;
import java.io.PrintWriter;

public class ExportDecomp extends GhidraScript {
	@Override
	public void run() throws Exception {
		String root = System.getenv().getOrDefault("LIBCOD1_EXPORT", "re/export");
		String folder = System.getenv().getOrDefault("LIBCOD1_SET", "misc"); // mp11, sp13
		File dir = new File(root, folder + "/" + currentProgram.getName());
		dir.mkdirs();

		DecompInterface dec = new DecompInterface();
		dec.openProgram(currentProgram);
		try (PrintWriter index = new PrintWriter(new File(dir, "functions.tsv"))) {
			index.println("addr\tname\tsize\tcallers");
			for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
				if (monitor.isCancelled())
					break;
				// skip data misanalysed as code (e.g. .rodata in the 1.1d .so): it only times out
				var blk = currentProgram.getMemory().getBlock(f.getEntryPoint());
				if (!f.isExternal() && (blk == null || !blk.isExecute()))
					continue;
				String addr = f.getEntryPoint().toString();
				index.printf("%s\t%s\t%d\t%d%n", addr, f.getName(), f.getBody().getNumAddresses(),
					f.getCallingFunctions(monitor).size());
				if (f.isThunk() || f.isExternal())
					continue;
				DecompileResults r = dec.decompileFunction(f, 60, monitor);
				if (r == null || !r.decompileCompleted())
					continue;
				String name = f.getName().replaceAll("[^A-Za-z0-9_]", "_");
				try (PrintWriter out = new PrintWriter(new File(dir, addr + "_" + name + ".c"))) {
					out.print(r.getDecompiledFunction().getC());
				}
			}
		}
		dec.dispose();
		println("exported " + currentProgram.getName() + " to " + dir);
	}
}
