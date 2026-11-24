// Export what the Phase 2 naming tools (tools/names/) need from an analyzed
// program. Read-only.
//   analyzeHeadless ... -postScript ExportNamingInputs.java <outDir>
//
// Writes into <outDir>:
//   func_bodies.csv  entry, lowest and highest body address (inclusive),
//                    body size, full name with namespace, name source
//   refs.csv         every memory reference made by an instruction in .text:
//                    instruction address, containing function entry, target,
//                    reference type, operand index
//@category ColdWinter

import java.io.File;
import java.io.PrintWriter;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSetView;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionIterator;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.Reference;

public class ExportNamingInputs extends GhidraScript {

	private static String hex(Address a) {
		return a == null ? "" : "0x" + a.toString(false);
	}

	private static String csv(String s) {
		if (s.contains(",") || s.contains("\"")) {
			return "\"" + s.replace("\"", "\"\"") + "\"";
		}
		return s;
	}

	@Override
	protected void run() throws Exception {
		String[] args = getScriptArgs();
		if (args.length < 1) {
			printerr("usage: ExportNamingInputs.java <outDir>");
			return;
		}
		File outDir = new File(args[0]);
		outDir.mkdirs();

		try (PrintWriter w = new PrintWriter(new File(outDir, "func_bodies.csv"), "UTF-8")) {
			w.println("entry,min,max,size,name,source");
			FunctionIterator it = currentProgram.getFunctionManager().getFunctions(true);
			while (it.hasNext() && !monitor.isCancelled()) {
				Function f = it.next();
				AddressSetView body = f.getBody();
				w.printf("%s,%s,%s,%d,%s,%s%n", hex(f.getEntryPoint()), hex(body.getMinAddress()),
					hex(body.getMaxAddress()), body.getNumAddresses(), csv(f.getName(true)),
					f.getSymbol().getSource());
			}
		}

		MemoryBlock text = currentProgram.getMemory().getBlock(".text");
		long count = 0;
		try (PrintWriter w = new PrintWriter(new File(outDir, "refs.csv"), "UTF-8")) {
			w.println("from,func,to,type,operand");
			InstructionIterator ii = currentProgram.getListing().getInstructions(
				currentProgram.getMemory().getLoadedAndInitializedAddressSet()
						.intersectRange(text.getStart(), text.getEnd()), true);
			while (ii.hasNext() && !monitor.isCancelled()) {
				Instruction ins = ii.next();
				Reference[] refs = ins.getReferencesFrom();
				if (refs.length == 0) {
					continue;
				}
				Function f = getFunctionContaining(ins.getAddress());
				for (Reference r : refs) {
					if (!r.getToAddress().isMemoryAddress()) {
						continue;
					}
					w.printf("%s,%s,%s,%s,%d%n", hex(ins.getAddress()),
						f == null ? "" : hex(f.getEntryPoint()), hex(r.getToAddress()),
						r.getReferenceType(), r.getOperandIndex());
					count++;
				}
			}
		}
		println("ExportNamingInputs wrote " + count + " references to " + outDir.getAbsolutePath());
	}
}
