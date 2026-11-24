// Apply the decoded SNR2 symbols (docs/data/retail_snr2_symbols.csv) to the
// retail program.
//
// Run as a pre-script (before auto-analysis, so the analyzers see the real
// function starts) and again as a post-script (to fix any function that
// analysis grew over a known start):
//   analyzeHeadless ... -preScript ImportSnr2Symbols.java <symbols.csv> [relocs.csv]
//                       -postScript ImportSnr2Symbols.java <symbols.csv> [relocs.csv]
//
// What it does:
//   - every symbol in an executable block that is not static data becomes a
//     function start. If the address sits inside a function that Ghidra grew
//     too far, CreateFunctionCmd carves the tail off that function, which
//     fixes the merged boundaries found in Phase 1;
//   - the function is named <member> inside a namespace for its class
//     (RWS::CEventHandler::RegisterMsg); the GCC 2.x mangled name is added as
//     a second label so it stays searchable;
//   - data symbols get a label (with the same class namespace);
//   - with a relocs CSV, each relocation site that refers to a netgame.rel
//     import gets an end-of-line comment and a "netgame.rel" bookmark.
//
// Prints counts at the end: functions created, functions already present,
// boundaries fixed (the start was inside another function), failures.
//@category ColdWinter

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.BookmarkType;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionManager;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.Namespace;
import ghidra.program.model.symbol.SourceType;
import ghidra.program.model.symbol.Symbol;
import ghidra.program.model.symbol.SymbolTable;

public class ImportSnr2Symbols extends GhidraScript {

	// Minimal CSV split that handles quoted fields
	static List<String> splitCsv(String line) {
		List<String> out = new ArrayList<>();
		StringBuilder cur = new StringBuilder();
		boolean quoted = false;
		for (int i = 0; i < line.length(); i++) {
			char c = line.charAt(i);
			if (quoted) {
				if (c == '"' && i + 1 < line.length() && line.charAt(i + 1) == '"') {
					cur.append('"');
					i++;
				}
				else if (c == '"') {
					quoted = false;
				}
				else {
					cur.append(c);
				}
			}
			else if (c == '"') {
				quoted = true;
			}
			else if (c == ',') {
				out.add(cur.toString());
				cur.setLength(0);
			}
			else {
				cur.append(c);
			}
		}
		out.add(cur.toString());
		return out;
	}

	static List<Map<String, String>> readCsv(File f) throws Exception {
		List<Map<String, String>> rows = new ArrayList<>();
		try (BufferedReader r = new BufferedReader(new FileReader(f))) {
			String header = r.readLine();
			if (header == null) {
				return rows;
			}
			List<String> cols = splitCsv(header);
			String line;
			while ((line = r.readLine()) != null) {
				if (line.isEmpty()) {
					continue;
				}
				List<String> vals = splitCsv(line);
				Map<String, String> row = new HashMap<>();
				for (int i = 0; i < cols.size(); i++) {
					row.put(cols.get(i), i < vals.size() ? vals.get(i) : "");
				}
				rows.add(row);
			}
		}
		return rows;
	}

	// Ghidra symbol names may not contain whitespace ("operator new")
	static String symbolName(String s) {
		return s.replaceAll("\\s+", "_");
	}

	Namespace namespaceFor(String cls) throws Exception {
		Namespace ns = currentProgram.getGlobalNamespace();
		if (cls == null || cls.isEmpty()) {
			return ns;
		}
		SymbolTable st = currentProgram.getSymbolTable();
		for (String part : cls.split("::")) {
			Namespace next = st.getNamespace(part, ns);
			if (next == null) {
				next = st.createNameSpace(ns, part, SourceType.IMPORTED);
			}
			ns = next;
		}
		return ns;
	}

	boolean isCode(Address a) {
		MemoryBlock b = currentProgram.getMemory().getBlock(a);
		return b != null && b.isExecute() && b.getName().equals(".text");
	}

	int created, existing, fixed, failed, labels;

	Function ensureFunction(Address a) throws Exception {
		FunctionManager fm = currentProgram.getFunctionManager();
		Function f = fm.getFunctionAt(a);
		if (f != null) {
			existing++;
			return f;
		}
		if (getInstructionAt(a) == null) {
			DisassembleCommand dis = new DisassembleCommand(a, null, true);
			dis.applyTo(currentProgram, monitor);
		}
		if (getInstructionAt(a) == null) {
			printerr("cannot disassemble at " + a);
			failed++;
			return null;
		}
		Function container = fm.getFunctionContaining(a);
		CreateFunctionCmd cmd = new CreateFunctionCmd(null, a, null, SourceType.IMPORTED);
		if (!cmd.applyTo(currentProgram, monitor)) {
			printerr("cannot create function at " + a + ": " + cmd.getStatusMsg());
			failed++;
			return null;
		}
		f = fm.getFunctionAt(a);
		if (f == null) {
			failed++;
			return null;
		}
		if (container != null) {
			// The start was inside a function Ghidra grew too far. The command
			// already carved the new body out of it; recompute what is left.
			CreateFunctionCmd.fixupFunctionBody(currentProgram, container, monitor);
			if (container.getBody().contains(a)) {
				printerr("boundary not fixed at " + a + " (still inside " +
					container.getEntryPoint() + ")");
			}
			fixed++;
		}
		else {
			created++;
		}
		return f;
	}

	void addLabel(Address a, String name, Namespace ns, boolean primary) throws Exception {
		SymbolTable st = currentProgram.getSymbolTable();
		for (Symbol s : st.getSymbols(a)) {
			if (s.getName().equals(name) && s.getParentNamespace().equals(ns)) {
				if (primary && !s.isPrimary()) {
					s.setPrimary();
				}
				return;
			}
		}
		Symbol s = st.createLabel(a, name, ns, SourceType.IMPORTED);
		if (primary) {
			s.setPrimary();
		}
		labels++;
	}

	@Override
	protected void run() throws Exception {
		String[] args = getScriptArgs();
		if (args.length < 1) {
			printerr("usage: ImportSnr2Symbols.java <symbols.csv> [relocs.csv]");
			return;
		}
		List<Map<String, String>> rows = readCsv(new File(args[0]));
		int functions = 0, data = 0, imports = 0;
		for (Map<String, String> row : rows) {
			String type = row.get("type");
			String mangled = row.get("mangled");
			String cls = row.get("class");
			String member = row.get("member");
			String kind = row.get("kind");
			if ("import".equals(type)) {
				imports++;
				continue;
			}
			Address a = toAddr(row.get("address"));
			Namespace ns = namespaceFor(cls);
			String name = symbolName(member == null || member.isEmpty() ? mangled : member);
			boolean dataKind = "static data".equals(kind) || "vtable".equals(kind) ||
				"absolute".equals(type);
			if (isCode(a) && !dataKind) {
				functions++;
				Function f = ensureFunction(a);
				if (f == null) {
					continue;
				}
				if (f.getSymbol().getSource() != SourceType.USER_DEFINED) {
					f.setParentNamespace(ns);
					f.setName(name, SourceType.IMPORTED);
				}
				if (!mangled.equals(name) || ns != currentProgram.getGlobalNamespace()) {
					addLabel(a, symbolName(mangled), currentProgram.getGlobalNamespace(), false);
				}
				setPlateComment(a, "SNR2 export: " + mangled + " (" + type + ")");
			}
			else {
				data++;
				addLabel(a, name, ns, true);
				if (!mangled.equals(name) || ns != currentProgram.getGlobalNamespace()) {
					addLabel(a, symbolName(mangled), currentProgram.getGlobalNamespace(), false);
				}
			}
		}

		int relocs = 0;
		if (args.length > 1) {
			for (Map<String, String> row : readCsv(new File(args[1]))) {
				Address site = toAddr(row.get("site"));
				String text = "netgame.rel import " + row.get("symbol") + " (" + row.get("reloc") + ")";
				setEOLComment(site, text);
				currentProgram.getBookmarkManager().setBookmark(site, BookmarkType.WARNING,
					"netgame.rel", text);
				relocs++;
			}
		}

		println(String.format(
			"ImportSnr2Symbols: %d function symbols (%d created, %d already functions, " +
				"%d split out of a larger function, %d failed), %d data symbols, %d new labels, " +
				"%d imports skipped, %d relocation sites marked",
			functions, created, existing, fixed, failed, data, labels, imports, relocs));
	}
}
