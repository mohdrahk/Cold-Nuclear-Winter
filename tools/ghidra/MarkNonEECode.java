// Keep code that is not normal EE user code out of the EE function list.
//
// Run as a pre-script (before auto-analysis) and again as a post-script:
//   analyzeHeadless ... -preScript MarkNonEECode.java docs/data/retail_exclusions.csv
//
// 1. The PS2 ELF loader maps every section as read/write/execute because the
//    boot ELF has one RWE LOAD segment. Only .text holds EE code, so the
//    execute flag is cleared on every other ELF section block (.vutext,
//    .rodata, .data and the small data sections). This stops the analyzers
//    from treating data words as code and is closer to the section flags.
// 2. Each range in the exclusions CSV (VU microcode, the embedded IOP module,
//    the libkernl kernel-mode blobs) loses any function and instruction,
//    becomes one byte array with a label, a plate comment and a "non-EE"
//    bookmark. Defined data cannot be disassembled again by later analysis.
//
// Prints the number of functions removed per range.
//@category ColdWinter

import java.io.File;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;
import java.util.Map;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSet;
import ghidra.program.model.data.ArrayDataType;
import ghidra.program.model.data.ByteDataType;
import ghidra.program.model.listing.BookmarkType;
import ghidra.program.model.listing.Function;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.SourceType;

public class MarkNonEECode extends GhidraScript {

	@Override
	protected void run() throws Exception {
		String[] args = getScriptArgs();
		if (args.length < 1) {
			printerr("usage: MarkNonEECode.java <exclusions.csv>");
			return;
		}

		int cleared = 0;
		for (MemoryBlock b : currentProgram.getMemory().getBlocks()) {
			if (b.getName().startsWith(".") && !b.getName().equals(".text") && b.isExecute()) {
				b.setExecute(false);
				cleared++;
			}
		}
		println("MarkNonEECode: cleared the execute flag on " + cleared + " ELF section blocks");

		List<Map<String, String>> rows = ImportSnr2Symbols.readCsv(new File(args[0]));
		for (Map<String, String> row : rows) {
			Address start = toAddr(row.get("start"));
			Address endExcl = toAddr(row.get("end"));
			Address last = endExcl.subtract(1);
			AddressSet range = new AddressSet(start, last);
			String name = row.get("name");

			List<Function> doomed = new ArrayList<>();
			Iterator<Function> it = currentProgram.getFunctionManager().getFunctionsOverlapping(range);
			while (it.hasNext()) {
				doomed.add(it.next());
			}
			for (Function f : doomed) {
				currentProgram.getFunctionManager().removeFunction(f.getEntryPoint());
			}

			currentProgram.getListing().clearCodeUnits(start, last, false);
			int len = (int) (endExcl.getOffset() - start.getOffset());
			createData(start, new ArrayDataType(ByteDataType.dataType, len, 1));
			createLabel(start, name, true, SourceType.IMPORTED);
			StringBuilder plate = new StringBuilder();
			plate.append("NOT EE USER CODE (").append(row.get("kind")).append("), excluded from recompilation\n");
			plate.append(row.get("reason"));
			if (!row.get("runtime_address").isEmpty()) {
				plate.append("\nRuns at ").append(row.get("runtime_address"));
			}
			if (!row.get("installed_by").isEmpty()) {
				plate.append(", installed by ").append(row.get("installed_by"));
			}
			setPlateComment(start, plate.toString());
			currentProgram.getBookmarkManager().setBookmark(start, BookmarkType.NOTE, "non-EE",
				name + ": " + row.get("kind"));
			println(String.format("MarkNonEECode: %s %s-%s (%s), removed %d functions", name, start,
				last, row.get("kind"), doomed.size()));
		}
	}
}
