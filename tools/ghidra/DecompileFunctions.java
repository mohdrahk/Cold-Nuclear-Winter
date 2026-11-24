// Decompile selected functions of an already analyzed program to a text file.
//
// Run against an existing project without re-analysis:
//   analyzeHeadless <projDir> <projName> -process <program> -noanalysis \
//       -scriptPath tools/ghidra -postScript DecompileFunctions.java <outFile> <spec>...
//
// Each <spec> is one of:
//   0x00123456        the function containing this address
//   refs:0x00123456   every function that references this address
//   name:FooBar       the function with this exact name
//@category ColdWinter

import java.io.File;
import java.io.PrintWriter;
import java.util.LinkedHashSet;
import java.util.Set;

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;

public class DecompileFunctions extends GhidraScript {

	@Override
	protected void run() throws Exception {
		String[] args = getScriptArgs();
		if (args.length < 2) {
			printerr("usage: DecompileFunctions.java <outFile> <spec>...");
			return;
		}
		Set<Function> funcs = new LinkedHashSet<>();
		for (int i = 1; i < args.length; i++) {
			String spec = args[i];
			if (spec.startsWith("refs:")) {
				Address target = toAddr(spec.substring(5));
				for (Reference r : getReferencesTo(target)) {
					Function f = getFunctionContaining(r.getFromAddress());
					if (f != null) {
						funcs.add(f);
					}
				}
			}
			else if (spec.startsWith("name:")) {
				for (Function f : getGlobalFunctions(spec.substring(5))) {
					funcs.add(f);
				}
			}
			else {
				Function f = getFunctionContaining(toAddr(spec));
				if (f != null) {
					funcs.add(f);
				}
			}
		}

		DecompInterface ifc = new DecompInterface();
		ifc.openProgram(currentProgram);
		try (PrintWriter w = new PrintWriter(new File(args[0]), "UTF-8")) {
			for (Function f : funcs) {
				w.printf("// ===== %s @ 0x%s =====%n", f.getName(),
					f.getEntryPoint().toString(false));
				DecompileResults res = ifc.decompileFunction(f, 120, monitor);
				if (res.decompileCompleted()) {
					w.println(res.getDecompiledFunction().getC());
				}
				else {
					w.println("// decompile failed: " + res.getErrorMessage());
				}
			}
		}
		finally {
			ifc.dispose();
		}
		println("DecompileFunctions wrote " + funcs.size() + " functions to " + args[0]);
	}
}
