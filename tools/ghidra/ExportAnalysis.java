// Phase 1 export for the Cold Winter recomp project.
//
// Run as a headless post-script after auto-analysis:
//   analyzeHeadless <projDir> <projName> -import <elf> \
//       -scriptPath tools/ghidra -postScript ExportAnalysis.java <outDir>
//
// Writes these files into <outDir> (created if missing):
//   summary.txt    program info, entry point, memory blocks, function and
//                  instruction counts, .text coverage
//   blocks.csv     memory blocks as Ghidra loaded them
//   functions.csv  one row per function: entry, name, body size, instruction
//                  count, caller and callee counts, thunk flag, name source
//   calls.csv      call graph edges (caller entry, callee entry)
//   strings.csv    defined strings with the functions that reference them
//   mnemonics.csv  instruction mnemonic histogram over all executable blocks
//   symbols.csv    non-default symbols (labels Ghidra did not invent)
//
// The script only reads the program. It never saves analysis changes.
//@category ColdWinter

import java.io.File;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.TreeSet;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSetView;
import ghidra.program.model.data.StringDataInstance;
import ghidra.program.model.listing.Data;
import ghidra.program.model.listing.DataIterator;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionIterator;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;
import ghidra.program.model.listing.Listing;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.ReferenceIterator;
import ghidra.program.model.symbol.SourceType;
import ghidra.program.model.symbol.Symbol;
import ghidra.program.model.symbol.SymbolIterator;

public class ExportAnalysis extends GhidraScript {

	private static String csv(String s) {
		if (s == null) {
			return "";
		}
		StringBuilder b = new StringBuilder();
		for (char c : s.toCharArray()) {
			if (c == '\n') {
				b.append("\\n");
			}
			else if (c == '\r') {
				b.append("\\r");
			}
			else if (c == '\t') {
				b.append("\\t");
			}
			else if (c < 0x20 || c == 0x7f) {
				b.append(String.format("\\x%02x", (int) c));
			}
			else {
				b.append(c);
			}
		}
		String out = b.toString();
		if (out.contains(",") || out.contains("\"")) {
			out = "\"" + out.replace("\"", "\"\"") + "\"";
		}
		return out;
	}

	private static String hex(Address a) {
		return a == null ? "" : "0x" + a.toString(false);
	}

	// Blocks that come from ELF sections. The EE language also maps hardware
	// regions and uncached RAM mirrors, which would repeat every string.
	private boolean isElfBlock(Address a) {
		MemoryBlock b = currentProgram.getMemory().getBlock(a);
		return b != null && b.getName().startsWith(".");
	}

	@Override
	protected void run() throws Exception {
		String[] args = getScriptArgs();
		if (args.length < 1) {
			printerr("usage: ExportAnalysis.java <outDir>");
			return;
		}
		File outDir = new File(args[0]);
		outDir.mkdirs();

		Listing listing = currentProgram.getListing();
		AddressSetView exec = currentProgram.getMemory().getExecuteSet();

		// Memory blocks
		try (PrintWriter w = new PrintWriter(new File(outDir, "blocks.csv"), "UTF-8")) {
			w.println("name,start,end,size,read,write,exec,initialized,overlay");
			for (MemoryBlock b : currentProgram.getMemory().getBlocks()) {
				w.printf("%s,%s,%s,%d,%b,%b,%b,%b,%b%n", csv(b.getName()), hex(b.getStart()),
					hex(b.getEnd()), b.getSize(), b.isRead(), b.isWrite(), b.isExecute(),
					b.isInitialized(), b.isOverlay());
			}
		}

		// Functions and call graph
		int funcCount = 0;
		int thunkCount = 0;
		int namedCount = 0;
		long bodyBytesInText = 0;
		MemoryBlock text = currentProgram.getMemory().getBlock(".text");
		Map<String, Integer> funcsPerBlock = new TreeMap<>();
		try (PrintWriter fw = new PrintWriter(new File(outDir, "functions.csv"), "UTF-8");
				PrintWriter cw = new PrintWriter(new File(outDir, "calls.csv"), "UTF-8")) {
			fw.println("entry,name,body_bytes,instructions,callers,callees,thunk,name_source,block");
			cw.println("caller,callee");
			FunctionIterator it = currentProgram.getFunctionManager().getFunctions(true);
			while (it.hasNext() && !monitor.isCancelled()) {
				Function f = it.next();
				funcCount++;
				if (f.isThunk()) {
					thunkCount++;
				}
				SourceType src = f.getSymbol().getSource();
				if (src != SourceType.DEFAULT) {
					namedCount++;
				}
				AddressSetView body = f.getBody();
				long insns = 0;
				InstructionIterator ii = listing.getInstructions(body, true);
				while (ii.hasNext()) {
					ii.next();
					insns++;
				}
				if (text != null) {
					bodyBytesInText +=
						body.intersectRange(text.getStart(), text.getEnd()).getNumAddresses();
				}
				Set<Function> callers = f.getCallingFunctions(monitor);
				Set<Function> callees = f.getCalledFunctions(monitor);
				MemoryBlock blk = currentProgram.getMemory().getBlock(f.getEntryPoint());
				String blkName = blk == null ? "" : blk.getName();
				funcsPerBlock.merge(blkName, 1, Integer::sum);
				fw.printf("%s,%s,%d,%d,%d,%d,%b,%s,%s%n", hex(f.getEntryPoint()),
					csv(f.getName()), body.getNumAddresses(), insns, callers.size(),
					callees.size(), f.isThunk(), src, csv(blkName));
				TreeSet<Address> sorted = new TreeSet<>();
				for (Function c : callees) {
					sorted.add(c.getEntryPoint());
				}
				for (Address c : sorted) {
					cw.printf("%s,%s%n", hex(f.getEntryPoint()), hex(c));
				}
			}
		}

		// Instruction histogram and coverage of executable blocks
		Map<String, Long> mnemonics = new TreeMap<>();
		long insnTotal = 0;
		long insnInText = 0;
		long insnOutsideFuncs = 0;
		InstructionIterator all = listing.getInstructions(exec, true);
		while (all.hasNext() && !monitor.isCancelled()) {
			Instruction ins = all.next();
			insnTotal++;
			if (text != null && text.contains(ins.getAddress())) {
				insnInText++;
			}
			if (getFunctionContaining(ins.getAddress()) == null) {
				insnOutsideFuncs++;
			}
			// Ghidra prefixes delay-slot instructions with '_'
			String mn = ins.getMnemonicString().toLowerCase();
			if (mn.startsWith("_")) {
				mn = mn.substring(1);
			}
			mnemonics.merge(mn, 1L, Long::sum);
		}
		try (PrintWriter w = new PrintWriter(new File(outDir, "mnemonics.csv"), "UTF-8")) {
			w.println("mnemonic,count");
			List<Map.Entry<String, Long>> rows = new ArrayList<>(mnemonics.entrySet());
			rows.sort((a, b) -> Long.compare(b.getValue(), a.getValue()));
			for (Map.Entry<String, Long> e : rows) {
				w.printf("%s,%d%n", csv(e.getKey()), e.getValue());
			}
		}

		// Defined strings and who references them
		int stringCount = 0;
		try (PrintWriter w = new PrintWriter(new File(outDir, "strings.csv"), "UTF-8")) {
			w.println("address,block,length,ref_functions,value");
			DataIterator di = listing.getDefinedData(true);
			while (di.hasNext() && !monitor.isCancelled()) {
				Data d = di.next();
				if (!StringDataInstance.isString(d) || !isElfBlock(d.getAddress())) {
					continue;
				}
				String value = StringDataInstance.getStringDataInstance(d).getStringValue();
				if (value == null) {
					continue;
				}
				stringCount++;
				TreeSet<String> refFuncs = new TreeSet<>();
				ReferenceIterator ri =
					currentProgram.getReferenceManager().getReferencesTo(d.getAddress());
				while (ri.hasNext()) {
					Reference r = ri.next();
					Function f = getFunctionContaining(r.getFromAddress());
					refFuncs.add(f == null ? hex(r.getFromAddress()) : hex(f.getEntryPoint()));
				}
				MemoryBlock blk = currentProgram.getMemory().getBlock(d.getAddress());
				w.printf("%s,%s,%d,%s,%s%n", hex(d.getAddress()),
					csv(blk == null ? "" : blk.getName()), d.getLength(),
					csv(String.join(" ", refFuncs)), csv(value));
			}
		}

		// Symbols that did not come from Ghidra's default naming
		int symbolCount = 0;
		Map<String, Integer> symbolsBySource = new HashMap<>();
		try (PrintWriter w = new PrintWriter(new File(outDir, "symbols.csv"), "UTF-8")) {
			w.println("address,name,type,source");
			SymbolIterator si = currentProgram.getSymbolTable().getAllSymbols(true);
			while (si.hasNext() && !monitor.isCancelled()) {
				Symbol s = si.next();
				if (s.getSource() == SourceType.DEFAULT || !s.getAddress().isMemoryAddress()) {
					continue;
				}
				symbolCount++;
				symbolsBySource.merge(s.getSource().toString(), 1, Integer::sum);
				w.printf("%s,%s,%s,%s%n", hex(s.getAddress()), csv(s.getName(true)),
					s.getSymbolType(), s.getSource());
			}
		}

		try (PrintWriter w = new PrintWriter(new File(outDir, "summary.txt"), "UTF-8")) {
			w.printf("program: %s%n", currentProgram.getName());
			w.printf("executable path: %s%n", currentProgram.getExecutablePath());
			w.printf("sha256: %s%n", currentProgram.getExecutableSHA256());
			w.printf("language: %s%n", currentProgram.getLanguageID());
			w.printf("compiler spec: %s%n", currentProgram.getCompilerSpec().getCompilerSpecID());
			Address entry = null;
			var eps = currentProgram.getSymbolTable().getExternalEntryPointIterator();
			if (eps.hasNext()) {
				entry = eps.next();
			}
			w.printf("entry point: %s%n", hex(entry));
			w.printf("image base: %s%n", hex(currentProgram.getImageBase()));
			w.printf("functions: %d (thunks %d, non-default names %d)%n", funcCount,
				thunkCount, namedCount);
			w.printf("functions per block: %s%n", funcsPerBlock);
			w.printf("instructions in executable blocks: %d (in .text %d, outside any function %d)%n",
				insnTotal, insnInText, insnOutsideFuncs);
			if (text != null) {
				w.printf(".text size: %d, bytes inside function bodies: %d (%.1f%%)%n",
					text.getSize(), bodyBytesInText, 100.0 * bodyBytesInText / text.getSize());
			}
			w.printf("defined strings: %d%n", stringCount);
			w.printf("non-default symbols: %d %s%n", symbolCount, symbolsBySource);
			w.printf("distinct mnemonics: %d%n", mnemonics.size());
		}
		println("ExportAnalysis wrote " + outDir.getAbsolutePath());
	}
}
