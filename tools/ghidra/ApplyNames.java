// Apply docs/data/retail_names.csv (tools/names/build_names.py) to the
// Phase 2 program. Run on the analyzed project without re-analysis:
//   analyzeHeadless <proj> cold_winter_phase2 -process SLUS_208.45 -noanalysis \
//       -scriptPath tools/ghidra -postScript ApplyNames.java docs/data/retail_names.csv
//
// For every row:
//   - kind "function": the function at the address gets the name, split on
//     "::" into a namespace path; a function is created first if needed
//     (disassembling first when the bytes are untouched, which happens for
//     library functions that nothing calls but a signature matched);
//   - other kinds: a primary label with the name;
//   - a plate comment records the source, confidence and evidence.
// Names imported from SNR2 (ImportSnr2Symbols.java) and names a person typed
// in Ghidra (USER_DEFINED) are never overwritten. Derived names use
// SourceType.ANALYSIS so they stay distinguishable from the SNR2 imports.
//@category ColdWinter

import java.io.File;
import java.util.List;
import java.util.Map;

import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.Namespace;
import ghidra.program.model.symbol.SourceType;
import ghidra.program.model.symbol.Symbol;
import ghidra.program.model.symbol.SymbolTable;
import ghidra.util.exception.DuplicateNameException;

public class ApplyNames extends GhidraScript {

	Namespace namespaceFor(String[] parts, int count) throws Exception {
		Namespace ns = currentProgram.getGlobalNamespace();
		SymbolTable st = currentProgram.getSymbolTable();
		for (int i = 0; i < count; i++) {
			Namespace next = st.getNamespace(parts[i], ns);
			if (next == null) {
				next = st.createNameSpace(ns, parts[i], SourceType.ANALYSIS);
			}
			ns = next;
		}
		return ns;
	}

	// Split "A::B::member" on "::" but keep "operator::..." style members whole
	static String[] split(String name) {
		int op = name.indexOf("::operator");
		if (op >= 0) {
			String head = name.substring(0, op);
			String[] h = head.isEmpty() ? new String[0] : head.split("::");
			String[] out = new String[h.length + 1];
			System.arraycopy(h, 0, out, 0, h.length);
			out[h.length] = name.substring(op + 2);
			return out;
		}
		return name.split("::");
	}

	boolean protectedSymbol(Symbol s) {
		return s != null && (s.getSource() == SourceType.IMPORTED ||
			s.getSource() == SourceType.USER_DEFINED);
	}

	@Override
	protected void run() throws Exception {
		String[] args = getScriptArgs();
		if (args.length < 1) {
			printerr("usage: ApplyNames.java <names.csv>");
			return;
		}
		List<Map<String, String>> rows = ImportSnr2Symbols.readCsv(new File(args[0]));
		int functions = 0, created = 0, labels = 0, kept = 0, failed = 0;
		MemoryBlock text = currentProgram.getMemory().getBlock(".text");
		for (Map<String, String> row : rows) {
			if ("snr2".equals(row.get("source"))) {
				continue;
			}
			Address a = toAddr(row.get("address"));
			String[] parts = split(row.get("name").replaceAll("\\s+", "_"));
			String leaf = parts[parts.length - 1];
			try {
				Namespace ns = namespaceFor(parts, parts.length - 1);
				String note = "Phase 2 name from " + row.get("source") + " (" +
					row.get("confidence") + "): " + row.get("evidence");
				if ("function".equals(row.get("kind")) && text.contains(a)) {
					Function f = getFunctionAt(a);
					if (f == null && getInstructionAt(a) == null && getDataAt(a) == null) {
						// a library function nothing calls (found by its signature)
						new DisassembleCommand(a, null, true).applyTo(currentProgram, monitor);
					}
					if (f == null) {
						CreateFunctionCmd cmd = new CreateFunctionCmd(null, a, null, SourceType.ANALYSIS);
						if (!cmd.applyTo(currentProgram, monitor) || getFunctionAt(a) == null) {
							printerr("ApplyNames: cannot create function at " + a);
							failed++;
							continue;
						}
						f = getFunctionAt(a);
						created++;
					}
					if (protectedSymbol(f.getSymbol())) {
						kept++;
						continue;
					}
					if (!(f.getName().equals(leaf) && f.getParentNamespace().equals(ns))) {
						f.setParentNamespace(ns);
						try {
							f.setName(leaf, SourceType.ANALYSIS);
						}
						catch (DuplicateNameException e) {
							// the extension's syscall patterns left a label with this name
							for (Symbol s : currentProgram.getSymbolTable().getSymbols(a)) {
								if (s.getName().equals(leaf) && s != f.getSymbol()) {
									s.delete();
								}
							}
							f.setName(leaf, SourceType.ANALYSIS);
						}
					}
					if (getPlateComment(a) == null) {
						setPlateComment(a, note);
					}
					functions++;
				}
				else {
					Symbol existing = getSymbolAt(a);
					if (protectedSymbol(existing)) {
						kept++;
						continue;
					}
					Symbol s = currentProgram.getSymbolTable().createLabel(a, leaf, ns,
						SourceType.ANALYSIS);
					s.setPrimary();
					if (getPlateComment(a) == null) {
						setPlateComment(a, note);
					}
					labels++;
				}
			}
			catch (Exception e) {
				printerr("ApplyNames: " + row.get("address") + " " + row.get("name") + ": " + e);
				failed++;
			}
		}
		println(String.format("ApplyNames: %d functions named (%d created), %d labels, " +
			"%d kept (SNR2 or user names), %d failed", functions, created, labels, kept, failed));
	}
}
